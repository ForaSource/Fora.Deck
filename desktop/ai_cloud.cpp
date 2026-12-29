#include <algorithm>
#include <QDateTime>
#include <QJsonDocument>
#include <QLocale>
#include <QNetworkReply>
#include <QTimer>
#include <QUuid>

#include "ai_cloud.h"
#include "ai_review.h"
#include "ai_service.h"
#include "DesktopService.h"
#include "localization.h"
#include "PluginProtocol.h"
#include "ProfileSettings.h"
#include "system_monitor.h"

namespace ai = foradeck::ai;
namespace {
bool event_enabled(const QSettings &settings, const QString &mode) {
    return settings.value("ai/events/" + mode, false).toBool();
}

}

bool AiCloud::valid_key(const QString &provider, const QString &key) {
    // Reject recognizable credentials for other services without hard-coding every possible new key format.
    if ((provider != "openai" && provider != "anthropic") || key.startsWith("github_pat_") ||
        (key.size() >= 4 && key.startsWith("gh") && key[3] == '_' && QStringLiteral("pousr").contains(key[2])) ||
        (provider == "openai" && key.startsWith("sk-ant-")) ||
        (provider == "anthropic" && key.startsWith("sk-") && !key.startsWith("sk-ant-")))
        return false;
    return !key.isEmpty() && key.size() <= 2048 &&
           std::ranges::all_of(key, [](QChar c) { return c.unicode() > 32 && c.unicode() < 127; });
}

namespace {
bool same_selection(const app_record &a, const app_record &b) {
    return a.id == b.id && a.name == b.name && a.configuration_id == b.configuration_id && a.path == b.path &&
           a.arguments == b.arguments && a.working_directory == b.working_directory && a.target_kind == b.target_kind &&
           a.default_launch_profile == b.default_launch_profile && a.tags == b.tags && a.aliases == b.aliases &&
           a.favorite == b.favorite;
}

int requests_today(const QSettings &settings) {
    return settings.value("ai/day").toString() == QDate::currentDate().toString(Qt::ISODate)
               ? std::max(0, settings.value("ai/count").toInt())
               : 0;
}

bool within_limit(const QSettings &settings) {
    return requests_today(settings) < std::clamp(settings.value("ai/daily_limit", 20).toInt(), 1, 500);
}
}

AiCloud::AiCloud(AiService &actions, DesktopService &service, SystemMonitor &monitor)
    : QObject(&actions), actions(actions), service(service), monitor(monitor),
      openai(service.settings, ProfileSecretStore::account::openai),
      anthropic(service.settings, ProfileSecretStore::account::anthropic) {
    for (auto *vault : {&openai, &anthropic}) {
        const auto id = vault == &openai ? QStringLiteral("openai") : QStringLiteral("anthropic");
        connect(vault, &ProfileSecretStore::changed, this, [this, id](bool saved) {
            finish(saved ? tr("Key saved for %1 in the system credential store.").arg(id)
                         : tr("Key removed for %1.").arg(id));
        });
        connect(vault, &ProfileSecretStore::busy_changed, this, &AiCloud::changed);
        connect(vault, &ProfileSecretStore::failed, this, [this](const QString &message) { fail(message); });
        connect(vault, &ProfileSecretStore::read_finished, this, [this, id](const QString &key) { send(id, key); });
    }
    connect(&service.workspace_runs(), &WorkspaceCoordinator::changed, this, [this] {
        auto &runs = this->service.workspace_runs();
        if (runs.active() || !runs.run_id() || runs.run_id() == last_run)
            return;
        last_run = runs.run_id();
        if (runs.outcome() == workspace_outcome::failed || runs.outcome() == workspace_outcome::partial)
            event_request("failure");
    });
    connect(&monitor, &SystemMonitor::updated, this, &AiCloud::sample);
    connect(&service, &DesktopService::applications_discovered, this, [this](const QVector<qint64> &ids) {
        if (ids.isEmpty() || !event_enabled(this->service.settings, "new_apps"))
            return;
        scanned_ids = QSet<qint64>(ids.cbegin(), ids.cend());
        event_request("new_apps");
        scanned_ids.clear();
    });
}

ProfileSecretStore *AiCloud::store(const QString &name) {
    return name == "openai" ? &openai : name == "anthropic" ? &anthropic : nullptr;
}

void AiCloud::set_status(const QString &message, const QString &details) {
    headline = message;
    // Testing a key must not replace the answer or the outcome of an earlier change.
    if (provider_operation)
        provider_feedback = message;
    else {
        if (details.isEmpty())
            markdown.clear();
        feedback = details.isEmpty() ? message : details;
    }
    emit changed();
}

void AiCloud::finish(const QString &message, const QString &details) {
    set_status(message, details);
    emit finished(message);
}

bool AiCloud::store_busy() const {
    return openai.is_busy() || anthropic.is_busy();
}

bool AiCloud::busy() const {
    return pending.has_value() || store_busy() || reply;
}

void AiCloud::configure() {
    const auto access = ai::permissions(service.settings, ai::channel::cloud);
    monitor.set_observing(!service.safe_mode() && access.allows("usage") &&
                          event_enabled(service.settings, "high_cpu"));
    high_since = last_sample = 0;
    high_reported = false;
    scanned_ids.clear();
    sent.clear();
    ++sent_revision;
    provider_feedback.clear();
    provider_operation = false;
    set_status({});
}

void AiCloud::save_key(const QString &provider, const QString &value) {
    auto *vault = store(provider);
    if (busy())
        return;
    provider_operation = true;
    if (!vault || !valid_key(provider, value))
        return finish(tr("Key not saved. Enter a valid key for the selected provider."));
    if (service.profile_busy() || service.restart_required())
        return finish(tr("The profile is unavailable. The key was not changed."));
    set_status(tr("Saving the key…"));
    vault->save(value);
}

void AiCloud::delete_key(const QString &provider) {
    auto *vault = store(provider);
    if (busy())
        return;
    provider_operation = true;
    if (!vault || service.profile_busy() || service.restart_required())
        return finish(tr("The profile is unavailable. The key was not changed."));
    set_status(tr("Removing the key…"));
    vault->remove();
}

void AiCloud::cancel() {
    ++generation;
    const auto requested = pending.has_value();
    const auto submitted = pending && pending->submitted;
    pending.reset();
    suggestions.clear();
    if (reply) {
        auto old = reply;
        reply.clear();
        old->abort();
    }
    actions.cancel_cloud();
    if (requested)
        finish(submitted ? tr("Request cancelled. Data already sent cannot be recalled.")
                         : tr("Request not sent. Cancelled."));
}

void AiCloud::fail(const QString &message) {
    if (!pending)
        return finish(message);
    const auto reason = !pending->submitted       ? tr("Request not sent. %1").arg(message)
                        : pending->mode == "test" ? tr("Connection check failed. %1").arg(message)
                                                  : tr("Request failed. %1").arg(message);
    pending.reset();
    suggestions.clear();
    finish(reason);
}

void AiCloud::sample() {
    if (!event_enabled(service.settings, "high_cpu"))
        return;
    if (high_load_event(monitor.summary()))
        event_request("high_cpu");
}

bool AiCloud::high_load_event(const QJsonObject &data) {
    const auto time = data.value("timestamp_ms").toInteger();
    if (time == last_sample)
        return false;
    if (time < last_sample || time - last_sample > 10000 || data.value("gap").toBool())
        high_since = 0;
    last_sample = time;
    const auto cpu = data.value("cpu_percent").toDouble(-1);
    if (!data.value("available").toBool() || cpu < 85) {
        high_since = 0;
        if (cpu >= 0 && cpu < 75)
            high_reported = false;
        return false;
    }
    if (!high_since)
        high_since = time;
    if (!high_reported && time - high_since >= 20000) {
        high_reported = true;
        return true;
    }
    return false;
}

void AiCloud::event_request(const QString &mode) {
    if (busy() || !event_enabled(service.settings, mode) || (cooldown.isValid() && cooldown.elapsed() < 60000))
        return;
    const auto access = ai::permissions(service.settings, ai::channel::cloud);
    if (!access.allows(mode == "failure" ? "reports" : mode == "new_apps" ? "apps.read" : "usage"))
        return;
    cooldown.start();
    ask(mode);
}

QVector<qint64> AiCloud::selected_ids() const {
    auto ids = service.selections();
    if (ids.isEmpty() && service.selection())
        ids.append(service.selection());
    return ids;
}

bool AiCloud::prepare(const QString &mode, const QString &task) {
    if (busy())
        return false;
    provider_operation = mode == "test";
    const auto reject = [this](const QString &reason) {
        finish(tr("Request not sent. %1").arg(reason));
        return false;
    };
    auto &settings = service.settings;
    const auto access = ai::permissions(settings, ai::channel::cloud);
    if (service.restart_required())
        return reject(tr("Restart Fora.Deck to finish updating the profile."));
    if (!service.is_ready() || service.profile_busy())
        return reject(tr("Wait for the profile to be ready."));
    if (service.safe_mode() || !access.enabled)
        return reject(tr("Cloud AI is disabled for this profile or session."));
    if (!within_limit(settings))
        return reject(tr("Daily request limit reached."));
    pending_request next;
    next.provider = settings.value("ai/provider").toString();
    next.model = settings.value("ai/model").toString();
    next.access = access;
    next.mode = mode;
    if (!store(next.provider) || !ai::valid_model(next.model))
        return reject(tr("Choose a provider and a valid model, then apply the settings."));
    const auto offer = [&](const QString &name) {
        const auto *entry = ai::find_tool("foradeck_" + name);
        if (entry && ai::available(*entry, access))
            next.actions.append(entry->name);
    };
    QString instruction;
    if (mode == "test") {
        instruction = "Reply OK to this connection check.";
    } else if (mode == "report" || mode == "failure") {
        auto &runs = service.workspace_runs();
        if (!access.allows("reports"))
            return reject(tr("Allow cloud access to run reports on the Access tab."));
        if (!runs.run_id() || runs.active())
            return reject(tr("First complete a workspace run."));
        if (mode == "failure" && !event_enabled(settings, mode))
            return false;
        next.run = runs.run_id();
        next.context.insert("workspace", runs.diagnostics());
        instruction = "Explain this completed run. Outcome 1=completed 2=partial 3=failed 4=cancelled. "
                      "Step states 7=ready 8=reused 9=positioned 10=unverified 11=skipped 12=failed 13=cancelled. "
                      "Identify unconfirmed results and suggest one safe next step.";
    } else if (mode == "usage" || mode == "high_cpu") {
        if (!access.allows("usage"))
            return reject(tr("Allow cloud access to system usage on the Access tab."));
        if (mode == "high_cpu" && !event_enabled(settings, mode))
            return false;
        const auto usage = AiService::usage_summary(monitor.summary());
        if (!usage.value("available").toBool()) {
            monitor.refresh();
            return reject(tr("Collecting system measurements. Try again in a few seconds."));
        }
        next.context.insert("measurements", usage);
        if (mode == "high_cpu")
            next.context.insert("minimum_duration_seconds", 20);
        instruction = "Explain the system load snapshot. Do not infer causation or recommend killing processes.";
    } else if (mode == "tags" || mode == "task" || mode == "new_apps") {
        if (!access.allows("apps.read"))
            return reject(tr("Allow the cloud provider to view applications on the Access tab."));
        if (mode == "new_apps" && !event_enabled(settings, mode))
            return false;
        QJsonArray rows;
        const auto ids = mode == "new_apps" ? scanned_ids.values() : selected_ids();
        next.selected.reserve(ids.size());
        for (const auto id : ids) {
            const auto *app = service.model.find(id);
            if (!app)
                return reject(tr("The selection changed. Review the selected applications."));
            const auto key = QString::number(id);
            if (next.selected.contains(key))
                continue;
            QJsonObject row{{"id", key}, {"name", app->name}};
            if (mode == "tags" && access.allows("tags.read"))
                row.insert("tags", QJsonArray::fromStringList(app->tags));
            rows.append(row);
            next.selected.insert(key, *app);
        }
        if (rows.isEmpty() && mode != "task")
            return reject(tr("Select applications in the library first."));
        next.context.insert("applications", rows);
        if (mode == "new_apps") {
            instruction = "Summarize these newly added applications. Suggest useful categories.";
        } else if (mode == "tags") {
            offer("assign_tags");
            if (next.actions.isEmpty())
                return reject(tr("Allow the cloud provider to manage tags on the Access tab."));
            instruction = "Group the selected applications by purpose using assign_tags. Use short single-word tags, "
                          "only IDs in the supplied selection and at most five tool calls.";
        } else {
            if (task.trimmed().isEmpty())
                return reject(tr("Describe what you want to do."));
            if (!rows.isEmpty()) {
                offer("assign_tags");
                offer("edit_app");
                offer("launch");
                if (access.allows("automation.edit"))
                    offer("add_workspace");
            }
            if (access.allows("targets.edit"))
                offer("add_app");
            offer("add_tag");
            offer("add_filter");
            instruction = task;
        }
    } else if (mode == "question") {
        if (task.trimmed().isEmpty())
            return reject(tr("Enter a question."));
        instruction = task;
    } else {
        return reject(tr("Choose a request type."));
    }
    if (!task.trimmed().isEmpty() && mode != "question" && mode != "task" && mode != "test")
        instruction += "\n" + task;
    const auto language = Localization::language(settings.value("interface/language", "system").toString());
    instruction += "\nAnswer in " + (language == "ru" ? QString("Russian.") : QString("English."));
    ai::payload_error error;
    const auto payload =
        ai::cloud_payload(next.provider, next.model, instruction, next.context, next.actions, access, &error);
    if (payload.isEmpty()) {
        if (error == ai::payload_error::task_too_long)
            return reject(tr("Shorten the request. The limit is 4,000 characters including instructions."));
        if (error == ai::payload_error::input_too_large)
            return reject(tr("The request is too large. Reduce the selection or shorten the request."));
        if (error == ai::payload_error::sensitive_input) {
            if (ai::contains_secret(instruction))
                return reject(tr("The request text may contain sensitive information. Check for passwords or keys."));
            const auto rows = next.context.value("applications").toArray();
            for (qsizetype i = 0; i < rows.size(); ++i) {
                const auto row = rows.at(i).toObject();
                if (ai::contains_secret(row.value("name").toString()))
                    return reject(tr("Check the name of application %1 in the list for a password or key.").arg(i + 1));
                for (const auto &tag : row.value("tags").toArray())
                    if (ai::contains_secret(tag.toString()))
                        return reject(
                            tr("Check the tags of application %1 in the list for a password or key.").arg(i + 1));
            }
            return reject(tr("The selected data may contain a password or key. Check it before retrying."));
        }
        return reject(tr("The request could not be prepared with the current permissions."));
    }
    next.payload = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    next.generation = ++generation;
    pending = std::move(next);
    return true;
}

void AiCloud::ask(const QString &mode, const QString &task) {
    if (!prepare(mode, task))
        return;
    set_status(tr("Reading the provider key from the system credential store…"));
    if (pending)
        store(pending->provider)->read();
}

bool AiCloud::valid() const {
    if (!pending || service.restart_required() || service.profile_busy() || !service.is_ready() || service.safe_mode())
        return false;
    const auto &settings = service.settings;
    const auto &request = *pending;
    if (generation != request.generation || request.provider != settings.value("ai/provider").toString() ||
        request.model != settings.value("ai/model").toString() ||
        request.access != ai::permissions(settings, ai::channel::cloud) ||
        (request.run && service.workspace_runs().run_id() != request.run))
        return false;
    if ((request.mode == "failure" || request.mode == "new_apps" || request.mode == "high_cpu") &&
        !event_enabled(settings, request.mode))
        return false;
    for (const auto &expected : request.selected) {
        const auto *app = service.model.find(expected.id);
        if (!app || !same_selection(*app, expected))
            return false;
    }
    return true;
}

void AiCloud::send(const QString &provider, const QString &key) {
    if (!pending || provider != pending->provider)
        return;
    if (!valid())
        return fail(tr("The request is no longer authorized."));
    if (!within_limit(service.settings))
        return fail(tr("Daily request limit reached."));
    if (!valid_key(provider, key))
        return fail(tr("No usable key was found for this provider and profile."));
    const auto first = provider == "openai";
    QNetworkRequest request(
        QUrl(first ? "https://api.openai.com/v1/responses" : "https://api.anthropic.com/v1/messages"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    request.setTransferTimeout(30000);
    if (first) {
        request.setRawHeader("Authorization", "Bearer " + key.toLatin1());
    } else {
        request.setRawHeader("x-api-key", key.toLatin1());
        request.setRawHeader("anthropic-version", "2023-06-01");
    }
    auto &settings = service.settings;
    const auto count = requests_today(settings);
    settings.setValue("ai/day", QDate::currentDate().toString(Qt::ISODate));
    settings.setValue("ai/count", count + 1);
    if (!profile_settings::sync(settings))
        return fail(tr("The request counter could not be saved."));
    auto *response = network.post(request, pending->payload);
    reply = response;
    const auto id = pending->generation;
    connect(response, &QNetworkReply::requestSent, this, [this, id, provider] {
        if (!pending || pending->generation != id || pending->submitted)
            return;
        pending->submitted = true;
        sent = pending->payload;
        ++sent_revision;
        set_status(tr("Request sent. Waiting for %1. This request may incur API charges.")
                       .arg(provider == "openai" ? "OpenAI" : "Claude"));
        if (pending && (pending->mode == "high_cpu" || pending->mode == "failure" || pending->mode == "new_apps"))
            actions.notify(summary());
    });
    auto bytes = std::make_shared<QByteArray>();
    response->setReadBufferSize(plugin_protocol::max_request_size + 1);
    connect(response, &QNetworkReply::readyRead, response, [response, bytes] {
        bytes->append(response->readAll());
        if (bytes->size() > plugin_protocol::max_request_size)
            response->abort();
    });
    QTimer::singleShot(45000, response, [response] {
        if (response->isRunning())
            response->abort();
    });
    connect(response, &QNetworkReply::finished, this, [this, response, id, bytes] {
        response->deleteLater();
        if (reply != response || id != generation)
            return;
        reply.clear();
        const int http = response->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (bytes->size() > plugin_protocol::max_request_size)
            return fail(tr("The provider response was too large."));
        if (http == 401 || http == 403)
            return fail(tr("The provider rejected the key or model access."));
        if (http == 429)
            return fail(tr("The provider rate limit or account quota was reached."));
        if (http > 0 && http != 200)
            return fail(tr("The provider returned HTTP %1.").arg(http));
        if (response->error() == QNetworkReply::TimeoutError ||
            response->error() == QNetworkReply::OperationCanceledError)
            return fail(tr("The connection timed out. No retry was sent."));
        if (response->error() != QNetworkReply::NoError || http != 200)
            return fail(tr("Could not reach the provider. Check your network connection."));
        bytes->append(response->readAll());
        receive(id, *bytes);
    });
    set_status(tr("Connecting to %1…").arg(first ? "OpenAI" : "Claude"));
}

void AiCloud::receive(quint64 id, const QByteArray &json) {
    if (!pending || id != pending->generation)
        return;
    pending->submitted = true;
    if (!valid())
        return fail(tr("The target or permissions changed. No changes were applied."));
    const auto answer = ai::parse_answer(pending->provider, json, pending->actions, pending->access);
    if (!answer)
        return fail(tr("Incomplete or unsupported response. No changes were applied."));
    const auto selected = [this](const QJsonValue &id) { return pending->selected.contains(id.toString()); };
    for (const auto &proposal : answer->actions) {
        const auto &args = proposal.arguments;
        const auto draft = args.value("draft").toObject();
        if ((args.contains("id") && !selected(args.value("id"))) ||
            !std::ranges::all_of(args.value("ids").toArray(), selected))
            return fail(tr("The response referred to an application outside your selection."));
        for (const auto *key : {"items", "steps"})
            for (const auto &item : draft.value(key).toArray())
                if (item.toObject().contains("applicationId") && !item.toObject().value("applicationId").isNull() &&
                    !selected(item.toObject().value("applicationId")))
                    return fail(tr("The response referred to an application outside your selection."));
    }
    if (pending->mode == "test") {
        pending.reset();
        return finish(tr("Connection successful."));
    }
    markdown = answer->text;
    feedback = markdown;
    pending->outcome = tr("Answer received.");
    if (pending->mode == "tags" && answer->actions.isEmpty()) {
        pending->outcome = tr("The model returned no supported tag changes.");
        feedback += "\n" + pending->outcome;
    }
    for (const auto &proposal : answer->actions)
        suggestions.enqueue(proposal);
    if (!suggestions.isEmpty()) {
        headline = tr("Answer received. Reviewing proposed actions…");
        emit changed();
    }
    apply_next();
}

void AiCloud::apply_next() {
    if (!pending)
        return;
    if (suggestions.isEmpty()) {
        const auto outcome = pending->outcome;
        pending.reset();
        finish(outcome, feedback);
        return;
    }
    if (!valid()) {
        pending.reset();
        suggestions.clear();
        const auto reason = tr("The remaining actions were stopped because the target or permissions changed.");
        return finish(reason, feedback + "\n" + reason);
    }
    auto proposal = suggestions.dequeue();
    const auto id = pending->generation;
    proposal.arguments.insert("requestId", QUuid::createUuid().toString(QUuid::Id128));
    actions.request(ai::channel::cloud, proposal.name, proposal.arguments, [this, id, proposal](QJsonObject result) {
        if (!pending || pending->generation != id)
            return;
        const auto state = result.value("status").toString(result.value("code").toString());
        if (!feedback.isEmpty())
            feedback += '\n';
        feedback += ai_review::action(proposal.name) + " — " + ai_review::outcome(state);
        if (state == "applied" && (proposal.name == "foradeck_assign_tags" || proposal.name == "foradeck_edit_app")) {
            const auto update = [this](const QJsonValue &target) {
                auto app = pending->selected.find(target.toString());
                if (app != pending->selected.end())
                    if (const auto *current = service.model.find(app->id))
                        *app = *current;
            };
            update(proposal.arguments.value("id"));
            for (const auto &target : proposal.arguments.value("ids").toArray())
                update(target);
        }
        if (result.contains("code") || state == "cancelled") {
            pending->outcome = ai_review::action(proposal.name) + " — " + ai_review::outcome(state);
            suggestions.clear();
        }
        emit changed();
        QTimer::singleShot(0, this, [this, id] {
            if (id == generation)
                apply_next();
        });
    });
}

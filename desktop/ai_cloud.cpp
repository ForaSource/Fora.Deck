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
            set_status(saved ? tr("Key saved for %1 in the system credential store.").arg(id)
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

void AiCloud::set_status(const QString &text) {
    feedback = text;
    emit changed();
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
    set_status({});
}

void AiCloud::save_key(const QString &provider, const QString &value) {
    auto *vault = store(provider);
    if (!vault || !valid_key(provider, value) || busy() || service.profile_busy() || service.restart_required())
        return set_status(tr("Enter a key for the selected provider and wait for outstanding operations."));
    vault->save(value);
}

void AiCloud::delete_key(const QString &provider) {
    auto *vault = store(provider);
    if (vault && !busy() && !service.profile_busy() && !service.restart_required())
        vault->remove();
}

void AiCloud::cancel() {
    ++generation;
    const auto requested = pending.has_value();
    pending.reset();
    suggestions.clear();
    if (reply) {
        auto old = reply;
        reply.clear();
        old->abort();
    }
    actions.cancel_cloud();
    if (requested)
        set_status(tr("Request cancelled. Data already sent cannot be recalled."));
}

void AiCloud::fail(const QString &message) {
    const auto automatic =
        pending && (pending->mode == "high_cpu" || pending->mode == "failure" || pending->mode == "new_apps");
    pending.reset();
    suggestions.clear();
    set_status(message);
    if (automatic)
        service.notify(message);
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

bool AiCloud::prepare(const QString &mode, const QString &task) {
    auto &settings = service.settings;
    const auto access = ai::permissions(settings, ai::channel::cloud);
    if (busy() || !service.is_ready() || service.safe_mode() || service.restart_required() || service.profile_busy() ||
        !access.enabled || !within_limit(settings))
        return false;
    pending_request next;
    next.provider = settings.value("ai/provider").toString();
    next.model = settings.value("ai/model").toString();
    next.access = access;
    next.mode = mode;
    if (!store(next.provider) || !ai::valid_model(next.model))
        return false;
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
        if (!access.allows("reports") || !runs.run_id() || runs.active() ||
            (mode == "failure" && !event_enabled(settings, mode)))
            return false;
        next.run = runs.run_id();
        next.context.insert("workspace", runs.diagnostics());
        instruction = "Explain this completed run. Outcome 1=completed 2=partial 3=failed 4=cancelled. "
                      "Step states 7=ready 8=reused 9=positioned 10=unverified 11=skipped 12=failed 13=cancelled. "
                      "Identify unconfirmed results and suggest one safe next step.";
    } else if (mode == "usage" || mode == "high_cpu") {
        if (!access.allows("usage") || (mode == "high_cpu" && !event_enabled(settings, mode)))
            return false;
        const auto usage = monitor.summary();
        if (!usage.value("available").toBool()) {
            monitor.refresh();
            return false;
        }
        next.context.insert("measurements", usage);
        if (mode == "high_cpu")
            next.context.insert("minimum_duration_seconds", 20);
        instruction = "Explain the system load snapshot. Do not infer causation or recommend killing processes.";
    } else if (mode == "tags" || mode == "task" || mode == "new_apps") {
        if (!access.allows("apps.read") || (mode == "new_apps" && !event_enabled(settings, mode)))
            return false;
        QJsonArray rows;
        auto selected = service.selections();
        if (selected.isEmpty() && service.selection())
            selected.append(service.selection());
        const QSet<qint64> ids(selected.cbegin(), selected.cend());
        if (mode != "new_apps" && ids.size() > 100)
            return false;
        for (const auto &app : service.catalog().applications) {
            if (mode == "new_apps" ? !scanned_ids.contains(app.id) : !ids.contains(app.id))
                continue;
            QJsonObject row{{"id", QString::number(app.id)}, {"name", app.name}};
            if (mode == "tags" && access.allows("tags.read"))
                row.insert("tags", QJsonArray::fromStringList(app.tags));
            rows.append(row);
            next.selected.append(app);
            if (rows.size() == 100)
                break;
        }
        if (rows.isEmpty() && mode != "task")
            return false;
        next.context.insert("applications", rows);
        if (mode == "new_apps") {
            instruction = "Summarize these newly added applications. Suggest useful categories.";
        } else if (mode == "tags") {
            offer("assign_tags");
            if (next.actions.isEmpty())
                return false;
            instruction = "Group the selected applications by purpose using assign_tags. Use short single-word tags, "
                          "only IDs in the supplied selection and at most five tool calls.";
        } else {
            if (task.trimmed().isEmpty())
                return false;
            if (!rows.isEmpty()) {
                offer("assign_tags");
                offer("edit_app");
                offer("launch");
                if (access.allows("automation.edit")) {
                    offer("add_workspace");
                    offer("add_scenario");
                }
            }
            if (access.allows("targets.edit"))
                offer("add_app");
            offer("add_tag");
            offer("add_filter");
            instruction = task;
        }
    } else if (mode == "question") {
        instruction = task;
    } else {
        return false;
    }
    if (!task.trimmed().isEmpty() && mode != "question" && mode != "task" && mode != "test")
        instruction += "\n" + task;
    const auto language = Localization::language(settings.value("interface/language", "system").toString());
    instruction += "\nAnswer in " + (language == "ru" ? QString("Russian.") : QString("English."));
    if (mode == "question" && task.trimmed().isEmpty())
        return false;
    const auto payload = ai::cloud_payload(next.provider, next.model, instruction, next.context, next.actions, access);
    if (payload.isEmpty())
        return false;
    next.payload = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    next.generation = ++generation;
    pending = std::move(next);
    return true;
}

void AiCloud::ask(const QString &mode, const QString &task) {
    if (busy())
        return;
    if (!prepare(mode, task)) {
        set_status(!within_limit(service.settings)
                       ? tr("Daily request limit reached.")
                       : tr("Check the saved model, permissions and selection. Reports must be complete and "
                            "measurements available. Do not include secrets."));
        return;
    }
    set_status(tr("Reading the provider key from the system credential store…"));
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
    if (!valid() || !within_limit(service.settings))
        return fail(tr("The request is no longer authorized."));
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
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return fail(tr("The request counter could not be saved."));
    sent = QString::fromUtf8(pending->payload);
    auto *response = network.post(request, pending->payload);
    reply = response;
    const auto id = pending->generation;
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
        if (response->error() != QNetworkReply::NoError || http != 200)
            return fail(http == 401 || http == 403 ? tr("The provider rejected the key or model access.")
                        : http == 429              ? tr("The provider rate limit or account quota was reached.")
                                      : tr("The provider request failed or timed out. No retry was sent."));
        bytes->append(response->readAll());
        receive(id, *bytes);
    });
    set_status(tr("Waiting for %1. This request may incur API charges.").arg(provider));
    if (pending && (pending->mode == "high_cpu" || pending->mode == "failure" || pending->mode == "new_apps"))
        service.notify(feedback);
}

void AiCloud::receive(quint64 id, const QByteArray &json) {
    if (!pending || id != pending->generation)
        return;
    if (!valid())
        return fail(tr("The target or permissions changed. No changes were applied."));
    const auto answer = ai::parse_answer(pending->provider, json, pending->actions, pending->access);
    if (!answer)
        return fail(tr("Incomplete or unsupported response. No changes were applied."));
    const auto selected = [this](const QJsonValue &id) {
        return std::ranges::any_of(pending->selected, [&](const auto &app) { return id == QString::number(app.id); });
    };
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
    feedback = answer->text;
    if (pending->mode == "tags" && answer->actions.isEmpty())
        feedback += "\n" + tr("The model returned no supported tag changes.");
    for (const auto &proposal : answer->actions)
        suggestions.enqueue(proposal);
    apply_next();
}

void AiCloud::apply_next() {
    if (!pending)
        return;
    if (suggestions.isEmpty()) {
        pending.reset();
        emit changed();
        service.notify(tr("AI request finished. Review the result in AI settings."));
        return;
    }
    if (!valid())
        return fail(feedback + "\n" +
                    tr("The remaining actions were stopped because the target or permissions changed."));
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
            for (auto &app : pending->selected) {
                const auto key = QString::number(app.id);
                if (proposal.arguments.value("id") == key || proposal.arguments.value("ids").toArray().contains(key))
                    if (const auto *current = service.model.find(app.id))
                        app = *current;
            }
        }
        if (result.contains("code") || state == "cancelled")
            suggestions.clear();
        emit changed();
        QTimer::singleShot(0, this, [this, id] {
            if (id == generation)
                apply_next();
        });
    });
}

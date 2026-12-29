#include <algorithm>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QJsonDocument>
#include <QPlainTextEdit>
#include <QTimer>
#include <QUuid>

#include "ai_cloud.h"
#include "ai_review.h"
#include "ai_service.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PluginProtocol.h"
#include "system_monitor.h"
#include "UiHelpers.h"

namespace ai = foradeck::ai;
namespace {
QString connection_model(const QSettings &settings) {
    return ai::model_key(settings.value("ai/provider").toString(), settings.value("ai/model").toString());
}

QString receipt_key(ai::channel origin, const QString &id) {
    return (origin == ai::channel::mcp ? "mcp/" : "cloud/") + id;
}

QDialog *approval_dialog(DesktopService &service, QWidget &window, const QString &title, const QString &message,
                         const QString &summary, const QJsonObject &details = {}) {
    auto *dialog = new QDialog(&window);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setWindowTitle(title);
    ui_context context;
    context.settings = &service.settings;
    if (summary.isEmpty())
        ui_helpers::prepare_dialog(dialog, context, {460, 160}, {320, 130});
    else
        ui_helpers::prepare_dialog(dialog, context, {560, 370});
    auto *layout = new QVBoxLayout(dialog);
    auto *caption = new QLabel(message);
    caption->setTextFormat(Qt::PlainText);
    caption->setWordWrap(true);
    layout->addWidget(caption);
    ai_review::add_summary(layout, summary, details, title);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(AiService::tr("Allow"));
    buttons->button(QDialogButtonBox::Ok)->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setFocus();
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QTimer::singleShot(90000, dialog, &QDialog::reject);
    return dialog;
}
}

AiService::AiService(DesktopService &service, QWidget &window)
    : QObject(&window), service(service), window(window), monitor(SystemMonitor::for_service(service)),
      catalog(service, &window), file_salt(QUuid::createUuid().toRfc4122()) {
    provider = new AiCloud(*this, service, monitor);
    connect(provider, &AiCloud::finished, this, &AiService::notify);
    server.setSocketOptions(QLocalServer::UserAccessOption);
    server.setMaxPendingConnections(1);
    connect(&server, &QLocalServer::newConnection, this, &AiService::accept_client);
    connect(&service, &DesktopService::profile_state_changed, this, [this] {
        if (this->service.files && this->service.files->is_saving())
            return;
        if (this->service.profile_busy() || this->service.restart_required()) {
            server.close();
            connection_id.clear();
            disconnect_client();
            provider->cancel();
        } else if (connection_id.isEmpty() && ai::permissions(this->service.settings, channel::mcp).enabled)
            reload();
    });
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &result) {
        if (result.state == operation_state::loading)
            return;
        auto work = worker_requests.take(result.id);
        if (!work)
            return;
        if (result.state == operation_state::completed)
            finish(work, {{"status", "applied"}});
        else
            finish(work, {{"code", result.state == operation_state::cancelled ? "cancelled" : "operation_failed"}});
    });
    connect(&service, &DesktopService::application_launch_finished, this,
            [this](qint64 id, const operation_result &result) {
                if (auto work = worker_requests.take(result.id)) {
                    if (result.state == operation_state::completed)
                        finish(work,
                               {{"status", "accepted"}, {"id", QString::number(id)}, {"ready", QJsonValue::Null}});
                    else
                        finish(work,
                               {{"code", result.state == operation_state::cancelled ? "cancelled" : "launch_failed"}});
                }
            });
    connect(&service, &DesktopService::scenario_changed, this, [this] {
        if (!this->service.is_scenario_active()) {
            ai_scenario = 0;
            scenario_still_allowed = {};
            this->service.scenario_authority.reset();
        }
    });
    connect(&service, &DesktopService::catalog_changed, this, [this] {
        if (ai_scenario && scenario_still_allowed && !scenario_still_allowed())
            this->service.cancel_scenario();
        auto &runs = this->service.workspace_runs();
        if (ai_run && runs.active() && runs.run_id() == ai_run && !runs.matches_catalog(this->service.catalog()))
            runs.cancel();
    });
    connect(&service.workspace_runs(), &WorkspaceCoordinator::changed, this, [this] {
        const auto &runs = this->service.workspace_runs();
        if (runs.active() || !runs.run_id() || runs.outcome() == workspace_outcome::none ||
            !(ai::permissions(this->service.settings, channel::mcp).allows("reports") ||
              ai::permissions(this->service.settings, channel::cloud).allows("reports")))
            return;
        auto report = runs.diagnostics();
        report.insert("active", false);
        if (!reports.isEmpty() && reports.first().value("run_id") == report.value("run_id"))
            reports.removeFirst();
        reports.prepend(report);
        if (reports.size() > 10)
            reports.removeLast();
    });
    reload();
}

AiService::~AiService() {
    server.close();
    disconnect_client();
    provider->cancel();
    cancel_cloud();
}

QString AiService::source(channel origin) const {
    return origin == channel::mcp                                         ? tr("External assistant")
           : service.settings.value("ai/provider").toString() == "openai" ? QStringLiteral("OpenAI")
                                                                          : QStringLiteral("Claude");
}

void AiService::notify(const QString &message) {
    if (banner && banner->window()->isVisible())
        banner->show_message(message);
    else
        service.notify(message);
}

void AiService::reload() {
    server.close();
    connection_id.clear();
    disconnect_client();
    provider->cancel();
    cancel_cloud();
    receipts.clear();
    detailed_receipts.clear();
    retained_targets = 0;
    reports.clear();
    provider->configure();
    if (!service.safe_mode() && !service.profile_busy() && !service.restart_required() &&
        ai::permissions(service.settings, channel::mcp).enabled) {
        const auto id = QUuid::createUuid().toString(QUuid::Id128);
        if (server.listen("foradeck-ai-" + id))
            connection_id = id;
        else
            notify(tr("Could not start the local AI connection."));
    }
    emit changed();
}

void AiService::revoke(channel origin) {
    const auto copy = receipts;
    for (const auto &work : copy)
        if (work->origin == origin && work->outcome.isEmpty())
            cancel(work, "revoked");
    if (origin == scan_channel && ai_scan && ai_scan == service.discovery_request_id && service.can_cancel_discovery())
        service.cancel_discovery();
    if (run_channel == origin) {
        auto &runs = service.workspace_runs();
        if (ai_run && runs.active() && runs.run_id() == ai_run)
            runs.cancel();
        ai_run = 0;
    }
    if (scenario_channel == origin && ai_scenario && service.is_scenario_active()) {
        service.cancel_scenario();
        ai_scenario = 0;
    }
}

void AiService::cancel_cloud() {
    revoke(channel::cloud);
}

void AiService::disconnect_client() {
    approved = false;
    reading = false;
    auto old = client;
    client.clear();
    if (old) {
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    if (pairing)
        pairing->reject();
    pairing.clear();
    revoke(channel::mcp);
    emit changed();
}

void AiService::accept_client() {
    while (auto *socket = server.nextPendingConnection()) {
        const auto access = ai::permissions(service.settings, channel::mcp);
        if (client || !access.enabled || !service.is_ready() || service.profile_busy() || service.restart_required()) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        client = socket;
        socket->setReadBufferSize(plugin_protocol::max_request_size + 1);
        connect(socket, &QLocalSocket::disconnected, this, &AiService::disconnect_client);
        connect(socket, &QLocalSocket::readyRead, this, &AiService::read_message);
        QStringList grants;
        for (const auto &[permission, title] : permission_labels())
            if (access.allows(permission))
                grants << "• " + title;
        if (grants.isEmpty())
            grants << tr("No access to your data or actions.");
        auto *dialog = approval_dialog(service, window, tr("Connect an assistant?"),
                                       tr("Allow only if you just started the connection. The other app may share "
                                          "these details with its provider."),
                                       (access.automatic ? tr("Automatic approval") : tr("Manual approval")) + "\n\n" +
                                           grants.join('\n'));
        pairing = dialog;
        dialog->setObjectName("ai_pairing");
        connect(dialog, &QDialog::finished, this, [this, socket, access](int decision) {
            pairing.clear();
            if (socket != client)
                return;
            if (decision != QDialog::Accepted || access != ai::permissions(service.settings, channel::mcp)) {
                disconnect_client();
                return;
            }
            approved = true;
            emit changed();
            read_message();
        });
        QTimer::singleShot(40000, dialog, &QDialog::reject);
        dialog->open();
    }
}

void AiService::read_message() {
    if (!client || !approved || reading)
        return;
    if (client->bytesAvailable() > plugin_protocol::max_request_size) {
        disconnect_client();
        return;
    }
    if (!client->canReadLine())
        return;
    const auto line = client->readLine();
    const auto payload = QJsonDocument::fromJson(line).object();
    const auto id = payload.value("id").toString();
    const auto name = payload.value("name").toString();
    if (!line.isValidUtf8() || payload.size() != 3 || !ai::valid_identifier(id) ||
        !payload.value("arguments").isObject() || name.isEmpty() || name.size() > 80) {
        disconnect_client();
        return;
    }
    reading = true;
    const auto sent = std::make_shared<bool>(false);
    const auto respond = [this, socket = client, id, sent](QJsonObject result) {
        if (*sent || !approved || !socket || socket != client)
            return;
        *sent = true;
        const auto encode = [&](const QJsonObject &value) {
            return QJsonDocument(QJsonObject{{"id", id}, {"result", value}}).toJson(QJsonDocument::Compact) + '\n';
        };
        auto bytes = encode(result);
        if (bytes.size() > plugin_protocol::max_frame_size)
            bytes = encode({{"code", "result_too_large"}});
        if (socket->bytesToWrite() > plugin_protocol::max_frame_size || socket->write(bytes) != bytes.size()) {
            disconnect_client();
            return;
        }
        reading = false;
        QTimer::singleShot(0, this, &AiService::read_message);
    };
    if (name == "tools/list") {
        respond({{"tools", ai::descriptors(ai::permissions(service.settings, channel::mcp))}});
        return;
    }
    const auto arguments = payload.value("arguments").toObject();
    const auto key = arguments.value("requestId").toString();
    request(channel::mcp, name, arguments, respond);
    // User approval may outlive the client's RPC deadline. A receipt is not a success response.
    if (!*sent && !key.isEmpty())
        QTimer::singleShot(800, this, [respond, key] { respond({{"status", "pending"}, {"requestId", key}}); });
}

bool AiService::current(const job &work) const {
    return work->active->load() && !service.safe_mode() && !service.restart_required() && service.is_ready() &&
           service.profile_status != operation_state::loading &&
           work->profile == service.catalog_profile_revision->load() &&
           work->access == ai::permissions(service.settings, work->origin) &&
           (work->origin != channel::cloud || work->model == connection_model(service.settings));
}

void AiService::log(const job &work, const QJsonObject &result) {
    const auto status = result.value("code").toString(result.value("status").toString("read"));
    entries.prepend(QDateTime::currentDateTime().toString("HH:mm") + "  ·  " + source(work->origin) + "\n" +
                    ai_review::action(work->entry->name) + " — " + ai_review::outcome(status));
    if (entries.size() > 100)
        entries.removeLast();
    emit changed();
}

void AiService::retain_targets(const job &work) {
    if (work->targets.isEmpty())
        return;
    if (work->origin != channel::mcp || work->outcome.value("status") != "applied") {
        work->targets = QVector<qint64>{};
        return;
    }
    work->targets.squeeze();
    retained_targets += work->targets.size();
    detailed_receipts.enqueue(work);
    while (retained_targets > target_budget) {
        auto oldest = detailed_receipts.dequeue();
        retained_targets -= oldest->targets.size();
        oldest->outcome.insert("itemCount", oldest->targets.size());
        oldest->outcome.insert("itemsExpired", true);
        oldest->targets = QVector<qint64>{};
    }
}

QJsonObject AiService::receipt(const job &work) {
    if (work->outcome.isEmpty())
        return {{"status", "pending"}, {"requestId", work->id}};
    auto result = work->outcome;
    if (!work->targets.isEmpty()) {
        QJsonArray items;
        for (const auto id : std::as_const(work->targets))
            items.append(QJsonObject{{"id", QString::number(id)}, {"status", "applied"}});
        result.insert("items", items);
    }
    return result;
}

void AiService::finish(const job &work, QJsonObject data) {
    if (!work->outcome.isEmpty())
        return;
    if (!work->interruption.isEmpty())
        data = work->interruption == "cancelled" ? QJsonObject{{"status", "cancelled"}}
                                                 : QJsonObject{{"code", work->interruption}};
    else if (!current(work))
        data = {{"code", "revoked"}};
    if (data.isEmpty())
        data = {{"code", "unavailable"}};
    work->outcome = data;
    retain_targets(work);
    auto complete = std::move(work->completed);
    log(work, data);
    if (complete)
        complete(receipt(work));
}

void AiService::cancel(const job &work, const QString &reason) {
    if (!work->outcome.isEmpty())
        return;
    const auto waiting = work->dialog || (catalog.confirmation && catalog.confirmation_session == work->active);
    // Closing a monitor prompt can complete the request synchronously.
    work->interruption = reason;
    work->active->store(false);
    if (!monitor.cancel_action(work->active) && !waiting && reason != "revoked")
        work->interruption = QStringLiteral("unconfirmed");
    if (work->dialog)
        work->dialog->reject();
    catalog.cancel_inactive();
    if (work->outcome.isEmpty())
        finish(work, {{"code", "cancelled"}});
}

void AiService::wait_for_worker(const job &work, quint64 request) {
    if (request)
        worker_requests.insert(request, work);
    else
        finish(work, {{"code", "busy"}});
}

void AiService::request(channel origin, const QString &name, QJsonObject args, completion completed) {
    const auto access = ai::permissions(service.settings, origin);
    if (!access.enabled || service.safe_mode() || service.restart_required() || !service.is_ready() ||
        service.profile_status == operation_state::loading)
        return completed({{"code", "unavailable"}});
    if (args.contains("requestId") && !ai::valid_identifier(args.value("requestId").toString()))
        return completed({{"code", "invalid_request_id"}});
    const auto id = args.take("requestId").toString();
    const auto key = receipt_key(origin, id);
    const auto previous = receipts.value(key);
    if (name == "foradeck_request_status" || name == "foradeck_cancel_request") {
        if (!previous || !args.isEmpty() || previous->profile != service.catalog_profile_revision->load() ||
            previous->access != access)
            return completed({{"code", "unknown_request"}});
        if (name == "foradeck_cancel_request")
            cancel(previous, "cancelled");
        return completed(receipt(previous));
    }
    const auto *entry = ai::find_tool(name);
    if (!entry)
        return completed({{"code", "unknown_tool"}});
    if (const auto failure = ai::validate(*entry, args, access); !failure.isEmpty())
        return completed({{"code", failure}});
    if (entry->write != !id.isEmpty() || (entry->write && !ai::valid_identifier(id)))
        return completed({{"code", "invalid_request_id"}});
    const auto fingerprint = QCryptographicHash::hash(
        name.toUtf8() + '\0' + QJsonDocument(args).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256);
    if (previous) {
        if (previous->fingerprint != fingerprint || previous->access != access ||
            previous->profile != service.catalog_profile_revision->load())
            return completed({{"code", "request_conflict"}});
        return completed(receipt(previous));
    }
    if (entry->write && (service.saving_catalog() || service.profile_busy() ||
                         std::ranges::any_of(receipts, [](const auto &item) { return item->outcome.isEmpty(); })))
        return completed({{"code", "busy"}});
    if (entry->write && receipts.size() >= 512)
        return completed({{"code", "session_limit"}});
    auto work = std::make_shared<task>();
    work->entry = entry;
    work->origin = origin;
    work->access = access;
    work->model = connection_model(service.settings);
    work->profile = service.catalog_profile_revision->load();
    work->id = id;
    work->fingerprint = fingerprint;
    work->completed = std::move(completed);
    if (entry->write) {
        receipts.insert(key, work);
        QTimer::singleShot(120000, this, [this, weak = std::weak_ptr<task>(work)] {
            if (const auto pending = weak.lock(); pending && pending->outcome.isEmpty())
                cancel(pending, "timeout");
        });
    }
    dispatch(work, args);
}

void AiService::confirm(const job &work, const QJsonObject &details, std::function<void()> apply) {
    if (!current(work))
        return finish(work, {{"code", "revoked"}});
    if (work->access.automatic && !work->entry->protected_action && !details.contains("arguments") &&
        !details.contains("externalResources")) {
        apply();
        return;
    }
    auto *dialog = approval_dialog(service, window, tr("Review AI action"),
                                   source(work->origin) + " · " + ai_review::action(work->entry->name),
                                   ai_review::summary(details), details);
    work->dialog = dialog;
    dialog->setObjectName("ai_confirm");
    connect(dialog, &QDialog::finished, this, [this, work, apply = std::move(apply)](int decision) {
        work->dialog.clear();
        if (decision != QDialog::Accepted)
            return finish(work, {{"status", "cancelled"}});
        if (!current(work) || service.profile_busy() || service.saving_catalog())
            return finish(work, {{"code", "stale_target"}});
        apply();
    });
    dialog->open();
}

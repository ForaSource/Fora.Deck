#include <optional>
#include <QApplication>
#include <QFutureWatcher>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>
#include <QTimer>

#include "DesktopService.h"
#include "NotificationBanner.h"
#include "ProfileSettings.h"
#include "service_settings.h"
#include "UiHelpers.h"

namespace {
using namespace metadata_service;
using namespace ui_helpers;
constexpr bool provider = (service_protocol::capabilities & service_protocol::metadata) != 0;

class ServiceSettings final : public QObject {
    Q_OBJECT
    DesktopService &service;
    QPointer<QWidget> initiator;
    QPointer<QDialog> confirmation;
    QPointer<NotificationBanner> notice;
    offer_queue offers;
    bool working = false;
    std::optional<action> managing;
    bool presenting_offer = false;
    QPointer<QDialog> waiting_for;
    availability current;

    preferences read() const {
        return {service.settings.value("service/offers").toUInt(),
                service.settings.value("service/disabled", false).toBool()};
    }

    bool writable() const { return !service.restart_required() && !service.profile_busy() && !service.safe_mode(); }

    void notify(const QString &message) {
        if (notice && notice->parentWidget() && notice->parentWidget()->isVisible())
            notice->show_message(message);
        else
            service.notify(message);
    }

    void remember(bool disabled) {
        const auto saved = offers.resolve(read(), disabled);
        if (!profile_settings::apply_changes(service.settings,
                                             {{"service/offers", saved.seen}, {"service/disabled", saved.disabled}}))
            notify(tr("Could not save your preference for Fora.Service."));
    }

    void present_offer() {
        if (!offers.pending || working || confirmation || waiting_for)
            return;
        if (!metadata_service::offer(current) || !writable() || !initiator || !initiator->isVisible() ||
            read().disabled) {
            offers.pending = 0;
            return;
        }
        if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
            waiting_for = modal;
            const auto retry = [this, modal] {
                if (waiting_for && waiting_for != modal)
                    return;
                waiting_for.clear();
                QTimer::singleShot(0, this, [this] {
                    if (offers.pending && !confirmation && !working && !waiting_for)
                        run();
                });
            };
            connect(modal, &QDialog::finished, this, retry, Qt::SingleShotConnection);
            connect(modal, &QObject::destroyed, this, retry, Qt::SingleShotConnection);
            return;
        }
        if (QApplication::activeModalWidget()) {
            offers.pending = 0;
            return;
        }
        confirm(initiator, action::install, true);
    }

    void run(std::optional<action> operation = {}, bool check_connection = false) {
        if (working)
            return;
        working = true;
        managing = operation;
        if (notice)
            notice->dismiss();
        emit changed();
        auto *watcher = new QFutureWatcher<result>(this);
        connect(watcher, &QFutureWatcher<result>::finished, this, [this, watcher, operation] {
            const auto response = watcher->result();
            watcher->deleteLater();
            working = false;
            managing.reset();
            current = response.after;
            emit changed();
            if (operation) {
                offers.pending = 0;
                if (response.operation == outcome::restart_required)
                    notify(tr("Restart Windows to finish changing Fora.Service. Regular scans remain available."));
                else if (response.operation == outcome::cancelled)
                    notify(tr("Cancelled. Search and drive measurements are still available."));
                else if (response.operation == outcome::failed && *operation != action::remove && current.managed &&
                         current.matches_package && current.current != state::ready)
                    notify(tr("Fora.Service is installed. Choose Check status to retry the connection."));
                else if (response.operation == outcome::failed)
                    notify(tr("Could not verify the change to Fora.Service. Check its status in File search."));
                else if (*operation == action::remove)
                    notify(tr("Fora.Service removed."));
                else {
                    if (writable() && service.files)
                        service.files->refresh_after_service_install();
                    notify(tr("Fora.Service is ready."));
                }
            } else {
                present_offer();
            }
        });
        watcher->setFuture(QtConcurrent::run([operation, check_connection] {
            return operation ? metadata_service::change(*operation)
                             : result{metadata_service::inspect(check_connection)};
        }));
    }

    static QString title(action operation) {
        switch (operation) {
        case action::install:
            return tr("Install Fora.Service");
        case action::update:
            return tr("Update Fora.Service");
        case action::remove:
            return tr("Remove Fora.Service");
        }
        return {};
    }

    void confirm(QWidget *parent, action operation, bool offer) {
        if (confirmation || working || !writable() || !allowed(operation, current))
            return;
        auto *dialog = new QDialog(parent->window());
        confirmation = dialog;
        presenting_offer = offer;
        dialog->setObjectName("service_confirmation");
        // This is a machine-wide trust decision. It must not be restyled by a plugin.
        dialog->setProperty("foradeckPluginProtected", true);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle("Fora.Service");
        ui_context context;
        context.settings = &service.settings;
        const bool local = current.local_build && operation != action::remove;
        prepare_dialog(dialog, context, {580, local ? 390 : 325}, {360, 280});
        auto *layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *body = new QWidget;
        auto *content =
            settings_layout(body, offer ? tr("Speed up file search and drive measurements?") : title(operation));
        if (operation == action::install)
            content->addWidget(label(tr("Fora.Service reads NTFS folders in batches to measure disk space. "
                                        "File search can also follow changes when a journal is available.")));
        else if (operation == action::update && current.different_build)
            content->addWidget(label(tr("This will briefly stop Fora.Service and replace it for all users with the "
                                        "build included with this app. The version number will stay the same.")));
        else
            content->addWidget(label(
                operation == action::remove
                    ? tr("This stops and removes the service for everyone on this computer. Each profile can still "
                         "search files and measure drives using a regular scan.")
                    : tr("Updating briefly stops the service for everyone on this computer. Regular scans stay "
                         "available.")));
        content->addWidget(label(tr("Windows may ask for administrator approval. The service runs on demand. It "
                                    "does not read file contents or change which folders you can access."),
                                 "muted"));
        if (local)
            content->addWidget(label(tr("This package is signed locally. Windows may show an unknown publisher. "
                                        "Continue only if you trust the build you are using."),
                                     "muted"));
        auto *accept = button(title(operation), operation == action::remove ? nullptr : "primary");
        accept->setObjectName("confirm_service_action");
        accept->setAutoDefault(false);
        auto *cancel = button(offer ? tr("Continue without acceleration") : tr("Cancel"));
        cancel->setDefault(true);
        content->addStretch();
        settings_actions(content, {accept, cancel});
        if (offer) {
            auto *disable = button(tr("Don’t ask again"), "quiet");
            disable->setAutoDefault(false);
            content->addWidget(disable, 0, Qt::AlignLeft);
            connect(disable, &QPushButton::clicked, dialog, [dialog] { dialog->done(2); });
        }
        layout->addWidget(scroll(body));
        connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
        connect(accept, &QPushButton::clicked, dialog, &QDialog::accept);
        connect(dialog, &QDialog::finished, this, [this, operation, offer](int code) {
            confirmation = nullptr;
            presenting_offer = false;
            if (!writable()) {
                offers.pending = 0;
                return;
            }
            if (offer)
                remember(code == 2);
            else
                offers.pending = 0;
            if (code == QDialog::Accepted)
                run(operation);
        });
        dialog->open();
    }

    QString description() const {
        if (managing == action::install)
            return tr("Installing Fora.Service…");
        if (managing == action::update)
            return tr("Updating Fora.Service…");
        if (managing == action::remove)
            return tr("Removing Fora.Service…");
        if (working)
            return tr("Checking Fora.Service…");
        if (current.different_build && allowed(action::update, current))
            return tr("A different build of Fora.Service is installed. Choose Update Fora.Service to use this build.");
        switch (current.current) {
        case state::absent:
            if (current.local_build && current.package_unverified)
                return tr("The service package does not match this build. Rebuild Fora.Deck to restore it.");
            if (current.package_expected && !current.verified_package && !current.package_unverified)
                return current.local_build
                           ? tr("Fora.Service.msi is missing. Rebuild Fora.Deck to restore it.")
                           : tr("Fora.Service.msi is missing. Reinstall Fora.Deck from your original package.");
            if (current.package_unverified)
                return tr("Windows could not verify the service package. Check its source and certificate, then choose "
                          "Check status. Regular scans remain available.");
            if (current.local_build && current.verified_package)
                return tr("Local package verified. Install Fora.Service to speed up updates on NTFS drives.");
            return current.verified_package
                       ? tr("Optional. Measure NTFS folders without a journal and use it for search updates when "
                            "available.")
                       : tr("Regular scans are active. Installing Fora.Service requires a verified package for this "
                            "version.");
        case state::stopped:
            return tr("Installed. Starts automatically when a local NTFS folder needs an update.");
        case state::ready:
            return tr("Ready to update file names and drive measurements on local NTFS drives.");
        case state::incompatible:
            return tr("This version of Fora.Service is incompatible. Regular scans are active.");
        case state::access_denied:
            return tr("Windows denied access to the Fora.Service connection. Regular scans are active.");
        case state::unavailable:
            return tr("Fora.Service could not be verified or did not respond. Regular scans are active.");
        }
        return {};
    }

public:
    explicit ServiceSettings(DesktopService &owner) : QObject(&owner), service(owner) {}

    static ServiceSettings *instance(DesktopService &service) {
        if (auto *existing = service.findChild<ServiceSettings *>(QString{}, Qt::FindDirectChildrenOnly))
            return existing;
        return new ServiceSettings(service);
    }

    void request(entry source, QWidget *parent) {
        if (!parent || !writable() || managing || (confirmation && !presenting_offer))
            return;
        const auto first = offers.request(read(), source, true);
        if (confirmation || !offers.pending)
            return;
        initiator = parent->window();
        if (first || (!working && !waiting_for))
            run();
    }

    void attach(QWidget *page) {
        auto *layout = static_cast<QVBoxLayout *>(page->layout());
        settings_section(layout, "Fora.Service");
        auto *banner = new NotificationBanner(service.settings);
        notice = banner;
        layout->addWidget(banner);
        connect(&service, &DesktopService::appearance_changed, banner, &NotificationBanner::refresh_appearance);
        auto *detail = label({}, "caption");
        detail->setObjectName("service_status");
        layout->addWidget(detail);
        auto *install = button(title(action::install));
        auto *update = button(title(action::update));
        auto *remove = button(title(action::remove), "quiet");
        auto *refresh = button(tr("Check status"), "quiet", "refresh");
        settings_actions(layout, {install, update, remove, refresh});
        const auto present = [=, this] {
            detail->setText(description());
            install->setVisible(allowed(action::install, current));
            update->setVisible(allowed(action::update, current));
            remove->setVisible(allowed(action::remove, current));
            for (auto *control : {install, update, remove, refresh})
                control->setEnabled(!working && writable());
        };
        connect(this, &ServiceSettings::changed, page, present);
        connect(&service, &DesktopService::profile_state_changed, page, present);
        connect(install, &QPushButton::clicked, page, [this, page] { confirm(page, action::install, false); });
        connect(update, &QPushButton::clicked, page, [this, page] { confirm(page, action::update, false); });
        connect(remove, &QPushButton::clicked, page, [this, page] { confirm(page, action::remove, false); });
        // Only a deliberate connection check may wake an idle service from Settings.
        connect(refresh, &QPushButton::clicked, page, [this] { run({}, true); });
        present();
        run();
    }

signals:
    void changed();
};
}

void service_settings::offer(DesktopService &service, entry source, QWidget *parent) {
    if (provider && enabled() && !service.safe_mode())
        ServiceSettings::instance(service)->request(source, parent);
}

void service_settings::append(DesktopService &service, QWidget *page) {
    if (provider && enabled() && !service.safe_mode())
        ServiceSettings::instance(service)->attach(page);
}

#include "service_settings.moc"

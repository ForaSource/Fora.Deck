#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <qtkeychain/keychain.h>

#include "GithubTokenStore.h"
#include "ProfileSettings.h"

namespace {
QString key_for(const ProfileSecretStore::account provider, const QString &profile) {
    using account = ProfileSecretStore::account;
    const auto address = QFileInfo(profile).absoluteFilePath().toUtf8();
    const auto prefix = provider == account::github   ? "github-updates/"
                        : provider == account::openai ? "ai/openai/"
                                                      : "ai/anthropic/";
    return prefix + QString::fromLatin1(QCryptographicHash::hash(address, QCryptographicHash::Sha256).toHex());
}
}

GithubTokenStore *GithubTokenStore::for_profile(QSettings &settings, QObject &service) {
    // The settings page can close and reopen while libsecret is waiting for the user.
    for (auto *child : service.children()) {
        auto *store = qobject_cast<GithubTokenStore *>(child);
        if (store && &store->settings == &settings)
            return store;
    }
    return new GithubTokenStore(settings, &service);
}

ProfileSecretStore::ProfileSecretStore(QSettings &settings, const account provider, QObject *const parent)
    : QObject(parent), settings(settings), provider(provider) {
}

QString ProfileSecretStore::migrated_profile() const {
    if (provider != account::github)
        return {};
    const auto previous = settings.value(profile_settings::previous_token_profile).toString();
    if (previous.isEmpty() || !QFileInfo(previous).isAbsolute())
        return {};
    const auto path = QFileInfo(previous).absoluteFilePath();
    const QFileInfo current(settings.fileName());
    // Portable migration keeps settings.ini in place. Installed migration copies it
    // from one of the two historical XLibrary locations beside Fora.Deck.
    if (path == current.absoluteFilePath())
        return path;
    const auto folder = current.absoluteDir();
    if (folder.dirName() == "Fora.Deck" && current.fileName() == "settings.ini") {
        const auto parent = QFileInfo(folder.absolutePath()).dir();
        if (path == parent.filePath("XLibrary/settings.ini") ||
            path == parent.filePath("XLibrary/XLibrary/settings.ini"))
            return path;
    }
    return {};
}

bool ProfileSecretStore::has_github_token() const {
    return settings.value(profile_settings::token_marker, false).toBool() &&
           (!settings.contains(profile_settings::previous_token_profile) || !migrated_profile().isEmpty());
}

QString ProfileSecretStore::credential_key() const {
    const auto previous = migrated_profile();
    return key_for(provider, previous.isEmpty() ? settings.fileName() : previous);
}

void ProfileSecretStore::start_job(const operation action, const QString &token) {
    if (is_busy())
        return;
    if (action != operation::read && settings.property("profile_locked").toBool()) {
        message = QCoreApplication::translate("Fora.Deck", "The profile is being restored or requires a restart.");
        emit failed(message);
        return;
    }
    message.clear();
    // A copied profile must work anonymously until it has its own credential.
    if (action == operation::read && provider == account::github && !has_github_token()) {
        emit read_finished({});
        return;
    }
    if (action != operation::read) {
        settings.setProperty("secret_writes", settings.property("secret_writes").toInt() + 1);
        if (provider == account::github)
            message = action == operation::write ? QCoreApplication::translate("Fora.Deck", "Saving token…")
                                                 : QCoreApplication::translate("Fora.Deck", "Deleting token…");
    }
    const auto previous = migrated_profile();
    const auto key = key_for(provider, previous.isEmpty() ? settings.fileName() : previous);
    active = action;
    emit busy_changed();
    dispatch(action, previous.isEmpty() ? "Fora.Deck" : "XLibrary", key, token);
}

void ProfileSecretStore::dispatch(const operation action, const QString &service, const QString &key,
                                  const QString &token) {
    QKeychain::Job *job = nullptr;
    if (action == operation::read) {
        job = new QKeychain::ReadPasswordJob(service, this);
    } else if (action == operation::write) {
        auto *write = new QKeychain::WritePasswordJob(service, this);
        write->setTextData(token);
        job = write;
    } else {
        job = new QKeychain::DeletePasswordJob(service, this);
    }
    job->setKey(key);
    job->setInsecureFallback(false);
    connect(job, &QKeychain::Job::finished, this, [this, action](QKeychain::Job *const finished) {
        if (finished->error() == QKeychain::EntryNotFound)
            complete(outcome::missing);
        else if (finished->error() != QKeychain::NoError)
            complete(outcome::failure);
        else if (action == operation::read)
            complete(outcome::success, static_cast<QKeychain::ReadPasswordJob *>(finished)->textData());
        else
            complete(outcome::success);
    });
    job->start();
}

void ProfileSecretStore::complete(const outcome result, const QString &value) {
    if (!active)
        return;
    const auto action = *active;
    active.reset();
    message.clear();
    if (action != operation::read)
        settings.setProperty("secret_writes", settings.property("secret_writes").toInt() - 1);
    if (result == outcome::missing && action == operation::read && provider == account::github) {
        message = QCoreApplication::translate(
            "Fora.Deck",
            "The saved GitHub token was not found. Save a new token or delete it from the update settings.");
    } else if (result == outcome::failure || (result == outcome::missing && action == operation::write)) {
        message = QCoreApplication::translate(
            "Fora.Deck",
            "Could not access the system secret store. Unlock it or check that a secret service is running.");
    } else if (action != operation::read && provider == account::github) {
        settings.setValue(profile_settings::token_marker, action == operation::write);
        if (action == operation::remove || migrated_profile().isEmpty())
            settings.remove(profile_settings::previous_token_profile);
        if (!profile_settings::sync(settings))
            message = QCoreApplication::translate(
                "Fora.Deck",
                "The system secret store was updated, but the settings file could not be saved. Please try again.");
    }
    emit busy_changed();
    if (!message.isEmpty())
        emit failed(message);
    else if (action == operation::read)
        emit read_finished(value);
    else
        emit changed(action == operation::write);
}

void ProfileSecretStore::read() {
    start_job(operation::read);
}

void ProfileSecretStore::save(const QString &token) {
    if (!token.isEmpty())
        start_job(operation::write, token);
}

void ProfileSecretStore::remove() {
    start_job(operation::remove);
}

bool ProfileSecretStore::pending_changes(const QSettings &settings) {
    return settings.property("secret_writes").toInt() > 0;
}

void ProfileSecretStore::lock_profile(QSettings &settings, const bool locked) {
    // Share state across stores without persisting it in the profile.
    settings.setProperty("profile_locked", locked);
}

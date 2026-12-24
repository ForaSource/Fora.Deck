#ifndef FORADECK_GITHUB_TOKEN_STORE_H
#define FORADECK_GITHUB_TOKEN_STORE_H

#include <QObject>
#include <QSettings>

namespace QKeychain {
class Job;
}

class ProfileSecretStore : public QObject {
    Q_OBJECT
public:
    enum class account { github, openai, anthropic };

private:
    enum class operation { read, write, remove };
    QSettings &settings;
    const account provider;
    bool busy = false;
    QString service_name() const;
    void start_job(QKeychain::Job *job, operation action);

public:
    static bool pending_changes(const QSettings &settings);
    static void lock_profile(QSettings &settings, bool locked);
    ProfileSecretStore(QSettings &settings, account provider, QObject *parent = nullptr);
    QString credential_key() const;
    bool has_github_token() const;
    bool is_busy() const { return busy; }
    void read();
    void save(const QString &token);
    void remove();

signals:
    void busy_changed();
    void read_finished(const QString &token);
    void changed(bool stored);
    void failed(const QString &message);
};

class GithubTokenStore : public ProfileSecretStore {
public:
    explicit GithubTokenStore(QSettings &settings, QObject *parent = nullptr)
        : ProfileSecretStore(settings, account::github, parent) {}
    bool has_token() const { return has_github_token(); }
};

#endif

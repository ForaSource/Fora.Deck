#ifndef FORADECK_GITHUB_TOKEN_STORE_H
#define FORADECK_GITHUB_TOKEN_STORE_H

#include <optional>
#include <QObject>
#include <QSettings>

class ProfileSecretStore : public QObject {
    Q_OBJECT
    friend class GithubTokenStore;

public:
    enum class account { github, openai, anthropic };

protected:
    enum class operation { read, write, remove };
    enum class outcome { success, missing, failure };
    virtual void dispatch(operation action, const QString &service, const QString &key, const QString &token);
    void complete(outcome result, const QString &value = {});

private:
    QSettings &settings;
    const account provider;
    std::optional<operation> active;
    QString message;
    QString migrated_profile() const;
    void start_job(operation action, const QString &token = {});

public:
    static bool pending_changes(const QSettings &settings);
    static void lock_profile(QSettings &settings, bool locked);
    ProfileSecretStore(QSettings &settings, account provider, QObject *parent = nullptr);
    QString credential_key() const;
    bool has_github_token() const;
    bool is_busy() const { return active.has_value(); }
    QString pending_message() const { return message; }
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
    Q_OBJECT
public:
    static GithubTokenStore *for_profile(QSettings &settings, QObject &service);
    explicit GithubTokenStore(QSettings &settings, QObject *parent = nullptr)
        : ProfileSecretStore(settings, account::github, parent) {}
    bool has_token() const { return has_github_token(); }
};

#endif

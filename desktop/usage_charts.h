#pragma once

#include <QWidget>

class UsageHistory;
struct app_record;

class UsageCharts final : public QWidget {
public:
    enum class scope { system, application };
    explicit UsageCharts(scope source, QWidget *parent = nullptr);
    void set_system(const UsageHistory &buffer, qint64 selected_time, bool fresh, bool cpu, bool memory);
    void set_application(const app_record *record, bool cpu, bool memory, qint64 timestamp_ms = 0);

protected:
    void hideEvent(QHideEvent *event) override;

private:
    struct point {
        qint64 time = 0;
        double cpu = -1;
        qint64 memory = -1;
        qint64 total = -1;
        double watts = -1;
        bool gap = false;
    };
    class Chart;
    QVector<Chart *> charts;
    QVector<point> samples;
    point current;
    qint64 application_id = 0;
    QString application_path;
    bool history = false;
    bool compact;
    void append_live(const point &value);
    void refresh(bool cpu, bool memory);
    void arrange();
};

#ifndef FORADECK_LIBRARY_SPLITTER_H
#define FORADECK_LIBRARY_SPLITTER_H

#include <functional>
#include <QSettings>
#include <QSplitter>

class LibrarySplitter : public QSplitter {
    QSettings &settings;
    bool details_requested = true;
    bool applying_layout = false;
    std::function<bool()> can_save_layout;

protected:
    QSplitterHandle *createHandle() override;
    void resizeEvent(QResizeEvent *event) override;

public:
    LibrarySplitter(QSettings &settings, QWidget *navigation, QWidget *center, QWidget *parent,
                    std::function<bool()> can_save_layout = {});
    void set_details(QWidget *details);
    void update_layout(bool show_details);
};

#endif

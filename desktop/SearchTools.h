#ifndef FORADECK_SEARCH_TOOLS_H
#define FORADECK_SEARCH_TOOLS_H

class DesktopService;
class QComboBox;
enum class file_search_target;
class QLineEdit;
class QWidget;
class SearchResults;

void scroll_search_form(QWidget *page);
QComboBox *search_choice(QWidget *parent = nullptr);
void populate_file_sources(QComboBox *target);
file_search_target file_source(const QComboBox &target);
void select_file_source(QComboBox &target, file_search_target current);
QWidget *search_tools(DesktopService &service, QLineEdit &input, QWidget *parent);
QWidget *file_search_switch(DesktopService &service, QWidget *parent, SearchResults *quick = nullptr);
QWidget *file_filter_controls(DesktopService &service, QLineEdit &input, QWidget *sources, QWidget *parent,
                              SearchResults *quick = nullptr);

#endif

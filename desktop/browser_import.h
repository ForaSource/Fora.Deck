#pragma once

#include <QStringList>

class QWidget;
struct ui_context;

enum class browser_import_scope { profile, window };

QStringList import_browser_links(const ui_context &context, QWidget *parent, const QString &family,
                                 const QString &browser_name, qsizetype limit,
                                 browser_import_scope scope = browser_import_scope::profile);

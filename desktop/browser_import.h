#pragma once

#include <QStringList>

class QWidget;
struct ui_context;

QStringList import_browser_links(const ui_context &context, QWidget *parent, const QString &family,
                                 const QString &browser_name, qsizetype limit);

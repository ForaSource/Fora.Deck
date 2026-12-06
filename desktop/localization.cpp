#include <QLocale>

#include "localization.h"

QString Localization::ShortcutTranslator::translate(const char *const context, const char *const source_text,
                                                    const char *, int) const {
    // Change only the Qt label; key codes and PortableText in settings remain unchanged.
    if (qstrcmp(context, "QShortcut") == 0 && qstrcmp(source_text, "Return") == 0)
        return QStringLiteral("Enter");
    return {};
}

QString Localization::language(const QString &preference) {
    if (preference == "system") {
        for (const auto &name : QLocale::system().uiLanguages()) {
            const auto candidate = QLocale(name).language();
            if (candidate == QLocale::Russian || candidate == QLocale::English)
                return candidate == QLocale::Russian ? "ru" : "en";
        }
    }
    return preference == "ru" ? "ru" : "en";
}

void Localization::apply(const QString &preference) {
    QCoreApplication::removeTranslator(&shortcut_names);
    QCoreApplication::removeTranslator(&russian);
    QCoreApplication::removeTranslator(&qt_russian);
    QCoreApplication::installTranslator(&shortcut_names);
    // English source text remains available for unknown locales or translation loading failures.
    if (language(preference) != "ru" || !russian.load(":/i18n/foradeck_ru.qm") ||
        !qt_russian.load(":/i18n/qt_widgets_ru.qm"))
        return;
    QCoreApplication::installTranslator(&qt_russian);
    QCoreApplication::installTranslator(&russian);
}

#include <algorithm>
#include <array>
#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QRegularExpressionValidator>

#include "DesktopService.h"
#include "FileQuery.h"
#include "SearchResults.h"
#include "SearchTools.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using search_query::file_expression;
using search_query::file_field;
using search_query::parse_file_expression;

QString translated(const char *text) {
    return QCoreApplication::translate("FileFilters", text);
}

QString condition_name(const QString &source, const search_query::file_condition &condition) {
    const auto raw = condition.span.text(source);
    const auto title = [&]() -> QString {
        switch (condition.field) {
        case file_field::video:
            return translated("Videos");
        case file_field::picture:
            return translated("Pictures");
        case file_field::audio:
            return translated("Audio");
        case file_field::document:
            return translated("Documents");
        case file_field::archive:
            return translated("Archives");
        case file_field::empty:
            return translated("Empty");
        case file_field::duplicate:
            return translated("Duplicates");
        case file_field::path: {
            const auto leaf = QFileInfo(QDir::fromNativeSeparators(raw.mid(5).remove('"'))).fileName();
            return translated("In %1").arg(leaf.isEmpty() ? condition.value : leaf);
        }
        case file_field::size:
            return translated("Size %1").arg(condition.inferred ? condition.value : raw.section(':', 1));
        case file_field::extension:
            return raw.section(':', 1).toUpper().replace(';', ", ");
        case file_field::created:
        case file_field::period: {
            const auto day = condition.inferred ? condition.period.label : raw.section(':', 1);
            const auto value = day.compare("today", Qt::CaseInsensitive) == 0       ? translated("today")
                               : day.compare("yesterday", Qt::CaseInsensitive) == 0 ? translated("yesterday")
                                                                                    : day;
            if (condition.field == file_field::created)
                return translated("Created %1").arg(value);
            if (condition.period.field == search_query::file_period::source::modified) {
                if (condition.inferred && value.contains(' '))
                    return value.first(1).toUpper() + value.mid(1);
                return translated("Modified %1").arg(value);
            }
            if (condition.period.field == search_query::file_period::source::opened)
                return translated("Opened %1").arg(value);
            return translated("Added %1").arg(value);
        }
        case file_field::tag:
            return '#' + condition.value;
        case file_field::exclusion:
            return raw;
        }
        return raw;
    }();
    return condition.negated ? translated("Exclude %1").arg(title) : title;
}

void name_chip(QPushButton &chip, const QString &source, const search_query::file_condition &filter, int width) {
    const auto description = condition_name(source, filter);
    chip.setAccessibleName(translated("Remove %1").arg(description));
    const auto token = filter.span.text(source);
    const auto detail = filter.inferred ? translated("Recognized from “%1”").arg(token) : token;
    chip.setToolTip((chip.accessibleName() + "\n" + detail).toHtmlEscaped());
    chip.setAccessibleDescription(detail);
    chip.setText(chip.fontMetrics().elidedText(description, Qt::ElideMiddle, width).replace('&', "&&") + "  ×");
    chip.setCursor(Qt::PointingHandCursor);
}

void change_query(QLineEdit &input, const QString &text) {
    if (text != input.text() && text.size() <= input.maxLength()) {
        // Keep one undo step for a graphical edit, just like typing in the field.
        input.selectAll();
        input.insert(text);
    }
    input.setFocus(Qt::ShortcutFocusReason);
}

QString filter_problem(const file_expression &expression) {
    if (!expression.valid())
        return expression.diagnostic();
    if (expression.conflicting())
        return translated("These filters do not overlap. Remove a condition or reset the filters.");
    return {};
}

class FileFilterDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(FileFilters)
    DesktopService &service;
    QLineEdit &input;
    const QString original;
    QString current;
    AdaptiveToolbar *existing = new AdaptiveToolbar;
    QList<QPushButton *> types;
    QLineEdit *formats = new QLineEdit;
    QLineEdit *folder = new QLineEdit;
    QComboBox *comparison = search_choice();
    QLineEdit *amount = new QLineEdit;
    QLineEdit *upper = new QLineEdit;
    QComboBox *units = search_choice();
    QComboBox *which_date = search_choice();
    QComboBox *when = search_choice();
    QDateEdit *specific = new QDateEdit(QDate::currentDate());
    QCheckBox *empty = new QCheckBox(tr("Empty files and folders"));
    QCheckBox *duplicates = new QCheckBox(tr("Verified duplicates"));
    QLabel *date_note = label(tr("Files without a creation date are skipped."), "caption");
    QLabel *status = label({}, "error");
    QLineEdit *preview = new QLineEdit;
    QPushButton *apply = button(tr("Apply filters"), "primary");
    bool refreshing = false;

    void refresh_chips() {
        while (auto *item = existing->takeAt(0)) {
            item->widget()->hide();
            item->widget()->deleteLater();
            delete item;
        }
        const auto expression = parse_file_expression(current);
        for (const auto &condition : expression.filters) {
            auto *chip = button({});
            chip->setAutoDefault(false);
            name_chip(*chip, current, condition, appearance::scaled(service.settings, 245));
            existing->addWidget(chip);
            connect(chip, &QPushButton::clicked, this, [this, start = condition.span.start] {
                current = parse_file_expression(current).without_filter(start);
                refresh_chips();
                refresh();
            });
        }
    }

    QStringList additions() const {
        QStringList result;
        for (const auto *type : types)
            if (type->isChecked())
                result.append(type->property("token").toString());
        if (!formats->text().trimmed().isEmpty()) {
            auto extensions = formats->text().trimmed().split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts);
            for (auto &item : extensions)
                if (item.startsWith('.'))
                    item.remove(0, 1);
            result.append("ext:" + extensions.join(';'));
        }
        const auto unit = units->currentText();
        if (!amount->text().trimmed().isEmpty() ||
            (comparison->currentIndex() == 2 && !upper->text().trimmed().isEmpty())) {
            auto value = "size:" + comparison->currentData().toString() + amount->text().trimmed() + unit;
            if (comparison->currentIndex() == 2)
                value += ".." + upper->text().trimmed() + unit;
            result.append(value);
        }
        if (when->currentIndex() > 0) {
            const auto day =
                when->currentIndex() == 3 ? specific->date().toString(Qt::ISODate) : when->currentData().toString();
            result.append(which_date->currentData().toString() + day);
        }
        if (!folder->text().trimmed().isEmpty())
            result.append("path:\"" + folder->text().trimmed() + '"');
        if (empty->isChecked())
            result.append("empty:");
        if (duplicates->isChecked())
            result.append("duplicate:");
        return result;
    }

    void refresh() {
        if (refreshing)
            return;
        upper->setVisible(comparison->currentIndex() == 2);
        specific->setVisible(when->currentIndex() == 3);
        date_note->setVisible(which_date->currentIndex() == 1 && when->currentIndex() > 0);
        auto text = current;
        auto expression = parse_file_expression(text);
        // Each added control is a separate constraint. Never splice it into one branch of an OR.
        for (const auto &token : additions()) {
            if (!expression.valid())
                break;
            const auto item = parse_file_expression(token);
            if (!item.valid() || item.filters.size() != 1 || item.filters.first().span.length != token.size()) {
                status->setText(item.valid() ? tr("Check the value of the filter.") : item.error);
                status->show();
                apply->setEnabled(false);
                return;
            }
            text = expression.with_filter(token);
            expression = parse_file_expression(text);
        }
        preview->setText(text);
        preview->setCursorPosition(0);
        preview->setToolTip(text.toHtmlEscaped());
        const auto issue = text.size() > input.maxLength() ? tr("Shorten the query before adding a filter.")
                                                           : filter_problem(expression);
        status->setText(issue);
        status->setVisible(!issue.isEmpty());
        apply->setEnabled(expression.valid() && text.size() <= input.maxLength() && input.text() == original);
    }

    void reset() {
        refreshing = true;
        current = parse_file_expression(current).without_filters();
        refresh_chips();
        for (auto *type : types)
            type->setChecked(false);
        for (auto *field : {formats, folder, amount, upper})
            field->clear();
        comparison->setCurrentIndex(0);
        when->setCurrentIndex(0);
        empty->setChecked(false);
        duplicates->setChecked(false);
        refreshing = false;
        refresh();
    }

    void browse() {
        const auto selected =
            QFileDialog::getExistingDirectory(this, tr("Choose a folder to search"), folder->text(),
                                              QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
        if (!selected.isEmpty())
            folder->setText(QDir::toNativeSeparators(selected));
    }

public:
    FileFilterDialog(DesktopService &owner, QLineEdit &field, QWidget *parent)
        : QDialog(parent), service(owner), input(field), original(input.text()), current(original) {
        setObjectName("file_filters_dialog");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("File filters"));
        ui_context context;
        context.settings = &owner.settings;
        prepare_dialog(this, context, {660, 744}, {345, 310});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, tr("Narrow your search"));
        body->setSpacing(8);
        body->addLayout(existing);
        refresh_chips();
        auto *type_row = new AdaptiveToolbar;
        const auto add_type = [&](const QString &title, const QString &token) {
            auto *choice = button(title);
            choice->setCheckable(true);
            choice->setAutoDefault(false);
            choice->setObjectName("filter_" + token);
            choice->setProperty("token", token + ':');
            choice->setToolTip(token + ':');
            type_row->addWidget(choice);
            types.append(choice);
            connect(choice, &QPushButton::clicked, this, [this, choice](bool checked) {
                if (checked)
                    for (auto *other : types)
                        if (other != choice)
                            other->setChecked(false);
                refresh();
            });
        };
        add_type(tr("Documents"), "document");
        add_type(tr("Pictures"), "picture");
        add_type(tr("Videos"), "video");
        add_type(tr("Audio"), "audio");
        add_type(tr("Archives"), "archive");
        body->addLayout(type_row);
        formats->setObjectName("filter_extensions");
        formats->setAccessibleName(tr("Extensions"));
        formats->setPlaceholderText(tr("Extensions, e.g. PDF, DOCX"));
        body->addWidget(formats);
        auto *size_row = new AdaptiveToolbar;
        body->addWidget(label(tr("File size"), "subheading"));
        body->addLayout(size_row);
        comparison->setAccessibleName(tr("Size comparison"));
        comparison->addItem(tr("Larger than"), ">");
        comparison->addItem(tr("Smaller than"), "<");
        comparison->addItem(tr("Between"), "");
        size_row->addWidget(comparison);
        amount->setObjectName("filter_size");
        amount->setAccessibleName(tr("Size"));
        amount->setPlaceholderText(tr("Any size"));
        upper->setAccessibleName(tr("Maximum size"));
        upper->setPlaceholderText(tr("Up to"));
        for (auto *value : {amount, upper}) {
            value->setMaxLength(26);
            value->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-9]+([.,][0-9]{0,6})?"), value));
            size_row->addWidget(value, 1);
        }
        units->setObjectName("filter_units");
        units->setAccessibleName(tr("Size unit"));
        units->addItems({"MB", "GB", "KB", "MiB", "GiB", "KiB", "B", "TB", "TiB"});
        size_row->addWidget(units);
        body->addWidget(label(tr("1 GB = 1,000 MB. 1 GiB = 1,024 MiB. A range includes both ends."), "caption"));
        auto *dates = new AdaptiveToolbar;
        body->addWidget(label(tr("Date"), "subheading"));
        body->addLayout(dates);
        which_date->setAccessibleName(tr("Date field"));
        which_date->addItem(tr("Modified"), "dm:");
        which_date->addItem(tr("Created"), "dc:");
        dates->addWidget(which_date);
        when->setAccessibleName(tr("Date"));
        when->addItem(tr("Any date"));
        when->addItem(tr("Today"), "today");
        when->addItem(tr("Yesterday"), "yesterday");
        when->addItem(tr("Specific date"));
        dates->addWidget(when);
        specific->setAccessibleName(tr("Specific date"));
        dates->addWidget(specific);
        body->addWidget(date_note);
        auto *location = new AdaptiveToolbar;
        body->addWidget(label(tr("Folder"), "subheading"));
        body->addLayout(location);
        folder->setObjectName("filter_folder");
        folder->setAccessibleName(tr("Folder"));
        folder->setPlaceholderText(tr("All connected folders"));
        location->addWidget(folder, 1);
        auto *choose = button(tr("Choose…"), "quiet", "folder");
        location->addWidget(choose);
        connect(choose, &QPushButton::clicked, this, &FileFilterDialog::browse);
        body->addWidget(label(tr("Includes subfolders within your search locations."), "caption"));
        auto *flags = new AdaptiveToolbar;
        flags->addWidget(empty);
        flags->addWidget(duplicates);
        body->addLayout(flags);
        auto *check = button(tr("Find duplicates…"), "quiet", "search");
        body->addWidget(check, 0, Qt::AlignLeft);
        body->addWidget(label(tr("Uses the last duplicate check. Searching never starts a comparison."), "caption"));
        connect(check, &QPushButton::clicked, this, [this] {
            reject();
            emit service.duplicate_check_requested();
        });
        scroll_search_form(contents);
        outer->addWidget(ui_helpers::scroll(contents), 1);
        preview->setObjectName("filter_query_preview");
        preview->setAccessibleName(tr("Search with these filters"));
        preview->setMaxLength(input.maxLength());
        preview->setReadOnly(true);
        preview->setPlaceholderText(tr("All matching files"));
        outer->addWidget(preview);
        outer->addWidget(status);
        auto *actions = new AdaptiveToolbar;
        auto *clear = button(tr("Reset filters"), "quiet");
        auto *cancel = button(QCoreApplication::translate("Fora.Deck", "Cancel"), "quiet");
        apply->setObjectName("apply_file_filters");
        apply->setDefault(true);
        actions->addWidget(clear, 1);
        actions->addWidget(cancel);
        actions->addWidget(apply);
        outer->addLayout(actions);
        connect(clear, &QPushButton::clicked, this, &FileFilterDialog::reset);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(apply, &QPushButton::clicked, this, [this] {
            if (original == input.text() && !service.profile_busy() && !service.restart_required())
                change_query(input, preview->text());
            accept();
        });
        for (auto *edit : {formats, folder, amount, upper})
            connect(edit, &QLineEdit::textChanged, this, &FileFilterDialog::refresh);
        for (auto *combo : {comparison, units, which_date, when})
            connect(combo, &QComboBox::currentIndexChanged, this, &FileFilterDialog::refresh);
        for (auto *flag : {empty, duplicates})
            connect(flag, &QCheckBox::toggled, this, &FileFilterDialog::refresh);
        connect(specific, &QDateEdit::dateChanged, this, &FileFilterDialog::refresh);
        connect(&input, &QLineEdit::textChanged, this, &FileFilterDialog::refresh);
        connect(&service, &DesktopService::profile_state_changed, this, &QDialog::reject);
        refresh();
    }
};

class FileFilterBar final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(FileFilters)
    DesktopService &service;
    QLineEdit &input;
    SearchResults *quick;
    QPushButton *filters = button(tr("Filters"), "quiet", "filter");
    std::array<QPushButton *, 2> chips{button({}), button({})};
    QPushButton *more = button({}, "quiet");
    QPushButton *clear = button(tr("Reset filters"), "quiet");
    QPushButton *check = button(tr("Find duplicates…"), "quiet", "search");
    QPushButton *suggestion = button({}, "quiet");
    QLabel *explanation = label({}, "caption");
    QLabel *issue = label({}, "error");
    file_expression expression;
    search_query::filter_hint hint;

    void open() {
        if (service.profile_busy() || service.restart_required())
            return;
        auto *dialog = new FileFilterDialog(service, input, this);
        connect(dialog, &QDialog::finished, this, [this] { input.setFocus(Qt::ShortcutFocusReason); });
        dialog->open();
    }

    void accept_hint() {
        if (hint.value.isEmpty())
            return;
        const auto choice = hint;
        input.setSelection(static_cast<int>(choice.span.start), static_cast<int>(choice.span.length));
        input.insert(choice.value);
        if (choice.value.endsWith("\"\""))
            input.cursorBackward(false);
        input.setFocus(Qt::ShortcutFocusReason);
    }

    void update_suggestion() {
        if (filters->isHidden())
            return;
        hint = input.hasSelectedText() ? search_query::filter_hint{}
                                       : search_query::suggest_file_filter(input.text(), input.cursorPosition());
        if (input.text().size() - hint.span.length + hint.value.size() > input.maxLength())
            hint = {};
        const bool available = !hint.value.isEmpty();
        suggestion->setVisible(available);
        if (available) {
            suggestion->setText(tr("%1  ·  Ctrl+Space").arg(hint.value));
            suggestion->setToolTip(hint.description);
            suggestion->setAccessibleDescription(hint.description);
        }
        auto note = available ? hint.description : QString{};
        if (!available && expression.uses(file_field::created))
            note = tr("Files without a creation date are skipped.");
        explanation->setText(note);
        explanation->setVisible(!note.isEmpty());
        const auto problem = filter_problem(expression);
        issue->setText(problem);
        issue->setVisible(!problem.isEmpty() && !available);
        setVisible(available || !problem.isEmpty() || !expression.filters.isEmpty());
    }

    void refresh() {
        const auto text = input.text();
        const auto trimmed = text.trimmed();
        const bool enabled = quick ? quick->files_only() || quick->mixed_search() : service.file_search_active();
        const auto calculation = search_query::calculate(text);
        const bool applicable = enabled && service.files->is_enabled() && !trimmed.startsWith('@') &&
                                !search_query::is_path(text) &&
                                !(calculation.recognized && (calculation.value || !search_query::file_pattern(text))) &&
                                (quick ? !quick->has_sample() : service.collection_options().expressions);
        filters->setVisible(applicable);
        if (!applicable) {
            hide();
            hint = {};
            return;
        }
        expression = parse_file_expression(text);
        const auto count = expression.filters.size();
        const auto shown = qMin<qsizetype>(count, chips.size());
        for (qsizetype i = 0; i < static_cast<qsizetype>(chips.size()); ++i) {
            auto *chip = chips[i];
            chip->setVisible(i < shown);
            if (i < shown)
                name_chip(*chip, text, expression.filters.at(i), appearance::scaled(service.settings, 220));
        }
        filters->setEnabled(expression.valid() && !service.profile_busy() && !service.restart_required());
        clear->setVisible(count > 0);
        more->setVisible(count > shown);
        more->setText("+" + QString::number(count - shown));
        check->setVisible(expression.uses(file_field::duplicate));
        update_suggestion();
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == &input && isVisible() && !hint.value.isEmpty() &&
            (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride)) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Space && key->modifiers() == Qt::ControlModifier) {
                if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
                    accept_hint();
                event->accept();
                return true;
            }
        }
        return QWidget::eventFilter(watched, event);
    }

public:
    FileFilterBar(DesktopService &owner, QLineEdit &field, QWidget *sources, QWidget *parent, SearchResults *results)
        : QWidget(parent), service(owner), input(field), quick(results) {
        setObjectName("file_filter_bar");
        filters->setObjectName("open_file_filters");
        filters->setAccessibleName(tr("Filters"));
        filters->setToolTip(tr("Filter by type, size, date or folder"));
        sources->layout()->addWidget(filters);
        auto *row = new AdaptiveToolbar;
        row->setSpacing(4);
        setLayout(row);
        for (qsizetype i = 0; i < static_cast<qsizetype>(chips.size()); ++i) {
            auto *chip = chips[i];
            chip->setObjectName("active_file_filter_" + QString::number(i));
            row->addWidget(chip);
            connect(chip, &QPushButton::clicked, this, [this, i] {
                if (i < expression.filters.size())
                    change_query(input, expression.without_filter(expression.filters.at(i).span.start));
            });
        }
        more->setAccessibleName(tr("Show all filters"));
        more->setToolTip(more->accessibleName());
        clear->setObjectName("reset_file_filters");
        suggestion->setObjectName("file_filter_suggestion");
        issue->setObjectName("file_filter_problem");
        row->addWidget(more);
        row->addWidget(clear);
        row->addWidget(check);
        row->addWidget(suggestion);
        row->addWidget(explanation, 1);
        row->addWidget(issue, 1);
        connect(filters, &QPushButton::clicked, this, &FileFilterBar::open);
        connect(more, &QPushButton::clicked, this, &FileFilterBar::open);
        connect(clear, &QPushButton::clicked, this, [this] { change_query(input, expression.without_filters()); });
        connect(check, &QPushButton::clicked, &service, &DesktopService::duplicate_check_requested);
        connect(suggestion, &QPushButton::clicked, this, &FileFilterBar::accept_hint);
        connect(&input, &QLineEdit::textChanged, this, &FileFilterBar::refresh);
        connect(&input, &QLineEdit::cursorPositionChanged, this, &FileFilterBar::update_suggestion);
        connect(&input, &QLineEdit::selectionChanged, this, &FileFilterBar::update_suggestion);
        input.installEventFilter(this);
        connect(&service, &DesktopService::navigation_changed, this, &FileFilterBar::refresh);
        connect(&service, &DesktopService::profile_state_changed, this, &FileFilterBar::refresh);
        connect(&service, &DesktopService::collection_changed, this, &FileFilterBar::refresh);
        connect(&service, &DesktopService::appearance_changed, this, &FileFilterBar::refresh);
        connect(service.files, &FileManager::configuration_changed, this, &FileFilterBar::refresh);
        connect(service.files, &FileManager::changed, this, &FileFilterBar::refresh);
        if (quick) {
            connect(quick, &SearchResults::mode_changed, this, &FileFilterBar::refresh);
            connect(quick, &SearchResults::sample_changed, this, &FileFilterBar::refresh);
        }
        refresh();
    }
};
}

QWidget *file_filter_controls(DesktopService &service, QLineEdit &input, QWidget *sources, QWidget *parent,
                              SearchResults *quick) {
    return new FileFilterBar(service, input, sources, parent, quick);
}

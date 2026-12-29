#include <QAbstractSpinBox>
#include <QButtonGroup>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSlider>

#include "DesktopService.h"
#include "PlatformIntegration.h"
#include "SearchResults.h"
#include "SearchTools.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

class SearchSegments final : public QFrame {
    QPushButton *selected = nullptr;
    WidgetMotion motion{this, 160};

    void align_selection(bool force = false) {
        if (selected && (force || motion.endValue().toRect() != selected->geometry()))
            motion.move(selected->geometry(), selected->geometry(), false);
    }

protected:
    bool event(QEvent *event) override {
        const bool handled = QFrame::event(event);
        if (event->type() == QEvent::Resize)
            align_selection(true);
        else if (event->type() == QEvent::Show || event->type() == QEvent::LayoutRequest)
            align_selection();
        return handled;
    }

    void paintEvent(QPaintEvent *event) override {
        QFrame::paintEvent(event);
        if (!selected)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(palette().highlight());
        const auto geometry = motion.currentValue().toRect();
        painter.drawRoundedRect(QRectF(geometry.isValid() ? geometry : selected->geometry()), 7, 7);
    }

public:
    explicit SearchSegments(QWidget *parent) : QFrame(parent) {
        connect(&motion, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
    }

    void select(QPushButton *button) {
        if (selected == button)
            return;
        const auto from = selected ? motion.currentValue().toRect() : button->geometry();
        selected = button;
        motion.move(from, selected->geometry(), from.isValid());
        update();
    }
};

void edit_filter(DesktopService &service, QLineEdit &input, QWidget *const parent, const saved_filter &record) {
    auto *dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(record.id ? QCoreApplication::translate("Fora.Deck", "Rename filter")
                                     : QCoreApplication::translate("Fora.Deck", "Save current filter"));
    dialog->setMinimumWidth(360);
    auto *layout = new QVBoxLayout(dialog);
    auto *name = new QLineEdit(record.name);
    name->setMaxLength(128);
    field(layout, QCoreApplication::translate("Fora.Deck", "Filter name"), name);
    auto *error = label("", "error");
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=, &service, record = record]() mutable {
        record.name = name->text().trimmed();
        if (record.name.isEmpty()) {
            error->setText(QCoreApplication::translate("Fora.Deck", "Enter a filter name."));
            return;
        }
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
        name->setEnabled(false);
        dialog->setProperty("request_id", QVariant::fromValue(service.save_filter(record)));
    });
    QObject::connect(&service, &DesktopService::operation_changed, dialog, [=](const operation_result &result) {
        if (result.id != dialog->property("request_id").toULongLong() || result.state == operation_state::loading)
            return;
        if (result.state == operation_state::completed)
            dialog->accept();
        else {
            error->setText(result.error.user_message);
            name->setEnabled(true);
            buttons->button(QDialogButtonBox::Save)->setEnabled(true);
        }
    });
    QObject::connect(dialog, &QDialog::finished, &input, [&input] { input.setFocus(); });
    dialog->open();
    name->setFocus();
    name->selectAll();
}
}

QWidget *search_tools(DesktopService &service, QLineEdit &input, QWidget *const parent) {
    auto *widget = new QWidget(parent);
    widget->setObjectName("search_tools");
    // Keep filter controls wired for future use, but unavailable in the current UI.
    widget->setEnabled(false);
    widget->hide();
    auto *root = new QVBoxLayout(widget);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);
    auto *help =
        label(QCoreApplication::translate("Fora.Deck", "#tag includes a tag; -#tag excludes it. All conditions apply."),
              "muted");
    root->addWidget(help);
    auto *row = new QHBoxLayout;
    root->addLayout(row);
    auto *tags = new QComboBox;
    tags->setObjectName("search_tag_suggestions");
    tags->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Tag suggestions"));
    tags->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    tags->setMinimumContentsLength(8);
    tags->setMaxVisibleItems(12);
    row->addWidget(tags);
    auto *filters = new QComboBox;
    filters->setObjectName("saved_filters");
    filters->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Saved filters"));
    filters->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    filters->setMinimumContentsLength(10);
    row->addWidget(filters, 1);
    const auto compact_button = [&, widget](const QString &title, const QString &icon) {
        auto *control = button("", "quiet");
        control->setIcon(appearance::icon(icon));
        control->setAccessibleName(title);
        control->setToolTip(title);
        control->setFixedWidth(appearance::scaled(service.settings, 36));
        control->setParent(widget);
        return control;
    };
    auto *save = compact_button(QCoreApplication::translate("Fora.Deck", "Save filter"), "add");
    auto *rename = compact_button(QCoreApplication::translate("Fora.Deck", "Rename filter"), "settings");
    auto *remove = compact_button(QCoreApplication::translate("Fora.Deck", "Remove filter"), "trash");
    row->addWidget(save);
    row->addWidget(rename);
    row->addWidget(remove);
    auto *state_row = new QHBoxLayout;
    root->addLayout(state_row);
    auto *state = label("", "muted");
    state->setObjectName("active_search_filters");
    state_row->addWidget(state, 1);
    auto *clear = compact_button(QCoreApplication::translate("Fora.Deck", "Clear all filters"), "x");
    state_row->addWidget(clear);

    const auto refresh = [=, &service, &input] {
        // The disabled panel must not rebuild two suggestions per tag on every keystroke.
        if (!widget->isEnabled() && widget->isHidden())
            return;
        const QSignalBlocker tag_blocker(tags);
        const QSignalBlocker filter_blocker(filters);
        tags->clear();
        tags->addItem(QCoreApplication::translate("Fora.Deck", "Insert tag…"));
        const auto before_cursor = input.text().left(input.cursorPosition());
        const auto token =
            before_cursor.section(QRegularExpression("\\s+", QRegularExpression::UseUnicodePropertiesOption), -1);
        const bool excluding = token.startsWith("-#");
        const bool editing_tag = excluding || token.startsWith('#');
        const auto prefix = editing_tag ? token.mid(excluding ? 2 : 1) : QString{};
        for (const auto &tag : service.catalog().tags)
            if (tag.normalized(QString::NormalizationForm_C)
                    .toCaseFolded()
                    .startsWith(prefix.normalized(QString::NormalizationForm_C).toCaseFolded())) {
                tags->addItem('#' + tag, '#' + tag);
                tags->addItem("-#" + tag, "-#" + tag);
            }
        filters->clear();
        filters->addItem(QCoreApplication::translate("Fora.Deck", "Saved filters"), qint64(0));
        for (const auto &record : service.catalog().filters) {
            if (record.collection)
                continue;
            filters->addItem(record.name, record.id);
            if (record.query == service.saved_filter_query() && record.section == service.section() &&
                record.tag == service.tag() && record.sort_mode == service.filter.sort_mode_value() &&
                record.sort_order == service.filter.sortOrder())
                filters->setCurrentIndex(filters->count() - 1);
        }
        const auto hint = SearchQuery(input.text()).tag_hint(service.catalog().tags);
        QStringList active;
        active.append(service.section() == "favorites" ? QCoreApplication::translate("Fora.Deck", "Favorites")
                      : service.section() == "running"
                          ? QCoreApplication::translate("Fora.Deck", "Running applications")
                          : QCoreApplication::translate("Fora.Deck", "Library"));
        for (const auto &tag : service.tags())
            active.append('#' + tag);
        if (!input.text().trimmed().isEmpty())
            active.append(input.text().simplified());
        const QStringList sorts{QCoreApplication::translate("Fora.Deck", "By name"),
                                QCoreApplication::translate("Fora.Deck", "Recent launches"),
                                QCoreApplication::translate("Fora.Deck", "Favorites first"),
                                QCoreApplication::translate("Fora.Deck", "By tags"),
                                QCoreApplication::translate("Fora.Deck", "By status")};
        active.append(sorts[service.filter.sort_mode_value()] + (service.filter.sortOrder() == Qt::DescendingOrder
                                                                     ? QStringLiteral(" ↓")
                                                                     : QStringLiteral(" ↑")));
        state->setText(QCoreApplication::translate("Fora.Deck", "Active: %1").arg(active.join(" · ")) +
                       (hint.isEmpty() ? QString{} : '\n' + hint));
        const bool enabled = service.is_ready() && !service.profile_busy() && !service.restart_required();
        save->setEnabled(enabled && (service.section() == "library" || service.section() == "favorites" ||
                                     service.section() == "running"));
        rename->setEnabled(enabled && filters->currentData().toLongLong() != 0);
        remove->setEnabled(rename->isEnabled());
        filters->setEnabled(enabled);
        tags->setEnabled(enabled && tags->count() > 1);
        clear->setEnabled(!input.text().isEmpty() || !service.tag().isEmpty() || service.section() != "library" ||
                          service.filter.sort_mode_value() != 0 || service.filter.sortOrder() != Qt::AscendingOrder);
    };
    QObject::connect(&input, &QLineEdit::textChanged, widget, refresh);
    QObject::connect(&input, &QLineEdit::cursorPositionChanged, widget, refresh);
    QObject::connect(&service, &DesktopService::catalog_changed, widget, refresh);
    QObject::connect(&service, &DesktopService::navigation_changed, widget, refresh);
    QObject::connect(&service, &DesktopService::profile_state_changed, widget, refresh);
    QObject::connect(&service.filter, &LibraryFilter::sort_changed, widget, refresh);
    QObject::connect(&service.filter, &LibraryFilter::query_changed, widget, refresh);
    QObject::connect(clear, &QPushButton::clicked, widget, [&service, &input] {
        service.clear_filters();
        input.setFocus();
    });
    QObject::connect(tags, &QComboBox::activated, widget, [=, &input](const int index) {
        if (index == 0)
            return;
        const auto text = input.text();
        auto start = input.cursorPosition();
        while (start > 0 && !text[start - 1].isSpace())
            --start;
        auto end = input.cursorPosition();
        while (end < text.size() && !text[end].isSpace())
            ++end;
        const auto token = text.mid(start, end - start);
        const auto suggestion = tags->itemData(index).toString();
        if (!token.startsWith('#') && !token.startsWith("-#")) {
            input.setCursorPosition(input.text().size());
            input.insert((input.text().isEmpty() || input.text().back().isSpace() ? QString{} : " ") + suggestion +
                         ' ');
        } else {
            input.setSelection(start, end - start);
            input.insert(suggestion + ' ');
        }
        input.setFocus();
    });
    QObject::connect(filters, &QComboBox::activated, widget, [=, &service, &input](const int index) {
        const auto id = filters->itemData(index).toLongLong();
        // Applying changes emits synchronous UI signals; never retain a reference into a widget model.
        for (const auto &record : service.catalog().filters)
            if (record.id == id) {
                const auto chosen = record;
                service.apply_filter(chosen);
                input.setFocus();
                break;
            }
    });
    QObject::connect(save, &QPushButton::clicked, widget, [=, &service, &input] {
        service.filter.set_query(input.text());
        edit_filter(service, input, widget,
                    {0,
                     {},
                     service.saved_filter_query(),
                     service.section(),
                     service.tag(),
                     service.filter.sort_mode_value(),
                     service.filter.sortOrder()});
    });
    QObject::connect(rename, &QPushButton::clicked, widget, [=, &service, &input] {
        for (const auto &record : service.catalog().filters)
            if (record.id == filters->currentData().toLongLong()) {
                edit_filter(service, input, widget, record);
                break;
            }
    });
    QObject::connect(remove, &QPushButton::clicked, widget, [=, &service] {
        const auto id = filters->currentData().toLongLong();
        if (id &&
            confirm(
                widget, QCoreApplication::translate("Fora.Deck", "Remove filter"),
                QCoreApplication::translate("Fora.Deck", "Remove the saved filter “%1”?").arg(filters->currentText())))
            service.remove_filter(id);
    });
    refresh();
    return widget;
}

void scroll_search_form(QWidget *page) {
    class WheelFilter final : public QObject {
    public:
        using QObject::QObject;
        bool eventFilter(QObject *watched, QEvent *event) override {
            // Let the page scroll without changing a filter, a budget or search permissions.
            if (event->type() == QEvent::Wheel) {
                event->ignore();
                return true;
            }
            return QObject::eventFilter(watched, event);
        }
    };
    auto *guard = new WheelFilter(page);
    for (auto *control : page->findChildren<QWidget *>())
        if (qobject_cast<QComboBox *>(control) || qobject_cast<QAbstractSpinBox *>(control) ||
            qobject_cast<QSlider *>(control))
            control->installEventFilter(guard);
}

QComboBox *search_choice(QWidget *parent) {
    // Let long alternatives use the popup width instead of permanently shrinking the results.
    class SearchChoice final : public QComboBox {
    public:
        using QComboBox::QComboBox;
        QSize sizeHint() const override {
            auto normal = QComboBox::sizeHint();
            const auto metrics = fontMetrics();
            const auto current = metrics.horizontalAdvance(currentText());
            int widest = current;
            for (int i = 0; i < count(); ++i)
                widest = qMax(widest, metrics.horizontalAdvance(itemText(i)));
            // Keep the style's own padding, arrow and icon width across platforms and text scales.
            normal.rwidth() -= qMax(0, widest - current - 4);
            return normal;
        }
        QSize minimumSizeHint() const override { return sizeHint(); }
        void showPopup() override {
            view()->setMinimumWidth(QComboBox::sizeHint().width());
            QComboBox::showPopup();
        }
    };
    auto *choice = new SearchChoice(parent);
    QObject::connect(choice, &QComboBox::currentIndexChanged, choice, [choice] {
        choice->setToolTip(choice->currentText());
        choice->updateGeometry();
    });
    return choice;
}

void populate_file_sources(QComboBox *target) {
    target->addItem(QCoreApplication::translate("Fora.Deck", "Everywhere"), "everywhere");
    target->addItem(QCoreApplication::translate("Fora.Deck", "By name"), "names");
    target->addItem(QCoreApplication::translate("Fora.Deck", "By content"), "content");
    target->addItem(QCoreApplication::translate("Fora.Deck", "Photos"), "photos");
    target->addItem(QCoreApplication::translate("Fora.Deck", "Video scenes"), "video");
    target->addItem(QCoreApplication::translate("Fora.Deck", "Document text"), "documents");
    target->addItem(QCoreApplication::translate("Fora.Deck", "Text in images"), "ocr");
    target->addItem(QCoreApplication::translate("Fora.Deck", "Speech"), "speech");
}

file_search_target file_source(const QComboBox &target) {
    const auto value = target.currentData();
    return value == "names"       ? file_search_target::names
           : value == "photos"    ? file_search_target::photos
           : value == "video"     ? file_search_target::video
           : value == "documents" ? file_search_target::documents
           : value == "ocr"       ? file_search_target::ocr
           : value == "speech"    ? file_search_target::speech
           : value == "content"   ? file_search_target::content
                                  : file_search_target::everywhere;
}

void select_file_source(QComboBox &target, file_search_target current) {
    target.setCurrentIndex(target.findData(current == file_search_target::names       ? "names"
                                           : current == file_search_target::photos    ? "photos"
                                           : current == file_search_target::video     ? "video"
                                           : current == file_search_target::documents ? "documents"
                                           : current == file_search_target::ocr       ? "ocr"
                                           : current == file_search_target::speech    ? "speech"
                                           : current == file_search_target::content   ? "content"
                                                                                      : "everywhere"));
}

QWidget *file_search_switch(DesktopService &service, QWidget *parent, SearchResults *quick) {
    auto *container = new QWidget(parent);
    auto *row = new AdaptiveToolbar;
    container->setLayout(row);
    auto *setup = button(QCoreApplication::translate("Fora.Deck", "Connect a folder"), "quiet", "folder");
    setup->setObjectName("connect_search_folder");
    setup->setToolTip(QCoreApplication::translate("Fora.Deck", "Find screenshots by text in a folder you choose."));
    row->addWidget(setup);
    QObject::connect(setup, &QPushButton::clicked, container,
                     [&service, container] { service.setup_file_search(container); });
    auto *segments = new SearchSegments(container);
    row->addWidget(segments);
    segments->setObjectName("file_search_switch");
    segments->setProperty("segmented", true);
    auto *layout = new QHBoxLayout(segments);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(2);
    auto *group = new QButtonGroup(segments);
    const auto make_segment = [=](const QString &text, const QString &name) {
        auto *control = new QPushButton(text, segments);
        control->setObjectName(name);
        control->setAccessibleName(text);
        control->setToolTip(text);
        control->setProperty("segment", true);
        control->setCheckable(true);
        control->setCursor(Qt::PointingHandCursor);
        group->addButton(control);
        layout->addWidget(control);
        return control;
    };
    auto *all = quick ? make_segment(QCoreApplication::translate("Fora.Deck", "All"), "search_all") : nullptr;
    auto *applications = make_segment(QCoreApplication::translate("Fora.Deck", "Applications"), "search_applications");
    auto *files = make_segment(QCoreApplication::translate("Fora.Deck", "Files"), "search_files");
    auto *target = search_choice(container);
    target->setObjectName("file_search_target");
    target->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Search files by"));
    populate_file_sources(target);
    row->addWidget(target);
    QObject::connect(target, &QComboBox::currentIndexChanged, segments, [target, &service, quick] {
        if (quick)
            quick->set_quick_target(file_source(*target));
        else
            service.set_file_target(file_source(*target));
    });
    const auto refresh = [=, &service] {
        const bool enabled = service.files->is_enabled();
        setup->setVisible(!enabled);
        auto policy = target->sizePolicy();
        policy.setRetainSizeWhenHidden(enabled && !quick);
        target->setSizePolicy(policy);
        if (segments->isHidden() == enabled)
            segments->setVisible(enabled);
        const bool combined = quick && quick->mixed_search();
        const bool files_only = quick ? quick->files_only() : service.searching_files();
        if (all)
            all->setChecked(combined);
        applications->setChecked(!combined && !files_only);
        files->setChecked(files_only);
        segments->select(combined ? all : files_only ? files : applications);
        const QSignalBlocker blocker(target);
        target->setVisible(files_only);
        select_file_source(*target, quick ? quick->file_target() : service.file_target());
    };
    if (quick) {
        QObject::connect(quick, &SearchResults::mode_changed, segments, refresh);
        QObject::connect(all, &QPushButton::clicked, quick,
                         [quick] { quick->set_quick_mode(SearchResults::quick_mode::all); });
    }
    QObject::connect(applications, &QPushButton::clicked, segments, [&service, quick] {
        if (quick)
            quick->set_quick_mode(SearchResults::quick_mode::applications);
        else
            service.set_searching_files(false);
    });
    QObject::connect(files, &QPushButton::clicked, segments, [&service, quick] {
        if (quick)
            quick->set_quick_mode(SearchResults::quick_mode::files);
        else
            service.set_searching_files(true);
    });
    QObject::connect(service.files, &FileManager::configuration_changed, segments, refresh);
    QObject::connect(&service, &DesktopService::file_target_changed, segments, refresh);
    QObject::connect(&service, &DesktopService::navigation_changed, segments, refresh);
    refresh();
    return container;
}

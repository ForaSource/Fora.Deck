function requirePages(info) {
    const ru = info && info.language === "ru";
    return foradeck.ui.panels.publish({
        title: ru ? "Короткий поиск" : "Short search",
        elements: [{type: "label", text: ru ? "Обновите Fora.Deck до версии с поддержкой страниц (ui.pages)."
                                            : "Update Fora.Deck to a version with sidebar pages (ui.pages)."}]
    });
}

if (typeof foradeck.describe === "function")
    foradeck.describe().then(startSearch, () => requirePages());
else
    requirePages();

function startSearch(info) {
    if (!Array.isArray(info.features) || !info.features.includes("ui.pages") || !foradeck.ui.pages)
        return requirePages(info);

    const apps = foradeck.catalog.applications;
    const pages = foradeck.ui.pages;
    const tr = (ru, en) => info.language === "ru" ? ru : en;
    const title = tr("Короткий поиск", "Short search");
    const styled = info.features.includes("ui.pages.layout");
    const missing = tr("Нет короткой подсказки", "No short hint");
    const tones = ["accent", "#83BCFF", "#FF938F", "#74D4B0"];
    const size = 6;
    let rows = [];
    const titleCounts = new Map();
    let corpus = "";
    let cursor = null;
    let offset = 0;
    let busy = false;
    let stale = false;

    function add(app) {
        const fields = [app.name].concat(app.aliases).join("\n").toLowerCase();
        const start = corpus.length;
        corpus += fields + "\n";
        const name = app.name.replace(/[\u0000-\u001f\u007f-\u009f\u00ad\u061c\u200b-\u200f\u2028-\u202e\u2060-\u206f\ufeff]/g, " ").trim();
        const label = name.length > 150 ? name.slice(0, 149).replace(/[\ud800-\udbff]$/, "") + "…" : name;
        const key = label.toLowerCase();
        titleCounts.set(key, (titleCounts.get(key) || 0) + 1);
        rows.push({id: app.id, label, fields, start, end: corpus.length});
    }

    function suggest(row) {
        const words = row.fields.match(/[a-zа-яё0-9]{2,}/g) || [];
        // The same term may occur more than once within its own card.
        for (let length = 2; length <= 8; ++length) {
            for (const word of words) {
                if (word.length < length)
                    continue;
                const term = word.slice(0, length);
                if (corpus.indexOf(term) >= row.start && corpus.indexOf(term, row.end) < 0)
                    return term;
            }
        }
        return "";
    }

    function render(message) {
        const elements = [];
        const page = {title, elements};
        if (styled)
            page.layout = {columns: 3, minColumnWidth: 250, maxWidth: 1280, gap: 16};
        function button(id, text, icon, variant) {
            elements.push(styled ? {type: "button", id, text, icon, variant} : {type: "button", id, text});
        }
        function notice(text, icon, tone) {
            elements.push(styled ? {type: "notice", text, icon, tone} : {type: "label", text});
        }
        if (message) {
            notice(message, "warning", "warning");
        } else if (cursor) {
            notice(tr("Загружено карточек — ", "Cards loaded — ") + rows.length, "database", "accent");
            button("more", tr("Продолжить загрузку", "Continue loading"), "download", "primary");
        } else if (!rows.length) {
            notice(tr("Библиотека пуста", "Your library is empty"), "library", "neutral");
        } else {
            const end = Math.min(offset + size, rows.length);
            const range = (offset + 1) + "–" + end + tr(" из ", " of ") + rows.length;
            if (styled) {
                page.badge = range;
                page.subtitle = tr("Введите выделенные символы в поиске библиотеки.",
                                   "Type the highlighted characters into library search.");
            } else {
                elements.push({type: "heading", text: range});
            }
            for (const row of rows.slice(offset, end)) {
                const label = row.label;
                const hint = suggest(row);
                const badge = "#" + row.id;
                if (!styled) {
                    elements.push({type: "label", text: label + "  ·  " + badge + "\n→  " + (hint || missing)});
                    continue;
                }
                const nameParts = label.match(/[a-zа-яё0-9]+/gi) || [];
                const capitals = (nameParts[0] || "").match(/[A-ZА-ЯЁ]/g) || [];
                const initials = capitals.length > 1 ? capitals.slice(0, 2).join("")
                    : nameParts.slice(0, 2).map(part => part[0]).join("").toUpperCase();
                const card = {type: "card", title: label || badge};
                if (label && titleCounts.get(label.toLowerCase()) > 1)
                    card.badge = badge;
                if (initials)
                    card.monogram = initials;
                else
                    card.icon = "app";
                if (hint) {
                    card.value = hint;
                    card.valueIcon = "keyboard";
                    card.tone = tones[initials.charCodeAt(0) % tones.length] || "accent";
                } else {
                    card.tone = "neutral";
                    card.text = missing;
                }
                elements.push(card);
            }
            if (offset > 0)
                button("prev", tr("Назад", "Previous"), "chevron_left", "secondary");
            if (end < rows.length)
                button("next", tr("Дальше", "Next"), "chevron_right", "primary");
        }
        button("refresh", tr("Обновить", "Refresh"), "refresh", message ? "primary" : "quiet");
        if (!message && !cursor && rows.length)
            notice(tr("Подсказки учитывают названия и псевдонимы. Имена файлов и другая раскладка могут дать дополнительные совпадения.",
                      "Hints use names and aliases. File names and alternate keyboard layouts may add matches."),
                   "info", "neutral");
        return pages.publish("short-search", page);
    }

    function reset() {
        rows = [];
        titleCounts.clear();
        corpus = "";
        cursor = null;
        offset = 0;
    }

    function load(remaining) {
        const options = {limit: 100};
        if (cursor)
            options.cursor = cursor;
        return apps.list(options).then(page => {
            if (stale)
                return;
            page.items.forEach(add);
            cursor = page.nextCursor;
            if (cursor && remaining > 1)
                return load(remaining - 1);
            return render();
        });
    }

    function run(action) {
        if (busy)
            return;
        busy = true;
        action().catch(error => {
            reset();
            return render(error.code === "permission_denied"
                ? tr("Разрешите чтение приложений в настройках плагина и нажмите «Обновить».",
                     "Grant Applications read access in plugin permissions, then refresh.")
                : tr("Не удалось построить подсказки. Обновите список.", "Could not build hints. Refresh to retry."));
        }).then(finish, finish);
    }

    function finish() {
        busy = false;
        if (stale) {
            stale = false;
            reset();
            run(() => render(tr("Библиотека изменилась. Обновите подсказки.", "Library changed. Refresh the hints.")));
        }
    }

    function refresh() {
        reset();
        return load(5);
    }

    apps.onChanged(() => {
        stale = true;
        if (!busy)
            finish();
    });
    pages.onInteraction(event => {
        if (event.page !== "short-search" || event.type !== "click" || busy)
            return;
        if (event.id === "refresh")
            run(refresh);
        else if (event.id === "more" && cursor)
            run(() => load(5));
        else if (event.id === "next" && offset + size < rows.length) {
            offset += size;
            run(() => render());
        } else if (event.id === "prev" && offset > 0) {
            offset -= size;
            run(() => render());
        }
    });
    run(refresh);
}

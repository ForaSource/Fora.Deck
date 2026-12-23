foradeck.describe().then(info => {
    if (!info.features.includes("ui.pages"))
        return;

    const ru = info.language === "ru";
    const pages = foradeck.ui.pages;
    let count = 0;
    pages.onInteraction(event => {
        if (event.page !== "counter" || event.type !== "click")
            return;
        count = event.id === "add" ? count + 1 : 0;
        pages.update("counter", {
            total: {text: String(count)},
            reset: {enabled: count > 0}
        });
    });
    return pages.publish("counter", {
        title: ru ? "Счётчик" : "Counter",
        elements: [
            {type: "label", text: ru ? "За этот сеанс" : "This session", muted: true},
            {type: "heading", id: "total", text: "0"},
            {type: "button", id: "add", text: ru ? "Добавить один" : "Add one"},
            {type: "button", id: "reset", text: ru ? "Сбросить" : "Reset", enabled: false}
        ]
    });
});

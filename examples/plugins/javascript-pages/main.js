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
        icon: info.features.includes("ui.pages.icon") ? counterIcon() : undefined,
        elements: [
            {type: "label", text: ru ? "За этот сеанс" : "This session", muted: true},
            {type: "heading", id: "total", text: "0"},
            {type: "button", id: "add", text: ru ? "Добавить один" : "Add one"},
            {type: "button", id: "reset", text: ru ? "Сбросить" : "Reset", enabled: false}
        ]
    });
});

function counterIcon() {
    return "data:image/png;base64," +
        "iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAAAXNSR0IArs4c6QAAAARnQU1BAACxjwv8YQUAAAAJcEhZcwAA" +
        "DsMAAA7DAcdvqGQAAAPZSURBVHhe7Zs/aBRBFMa3TJkyZUrLlJZXWqa0TJkugZvV2HjJXdAixRWCEbEQEYOCCCkSFEW0CaJ4" +
        "hYKCooh/YhcQ8YoUJ2/2ctm8N7M7b/Mt2Vv94AeBe3k3883su3fDXBT9V0GtnjsddZqNqG3mok68fGLY9282LKWqZaailXg+" +
        "asfbUSceVJa22YlWzFLUOj/Np1BMrYXJxG3TF29Wecy6XbjCslsr3pOJxwnTj9rNs3xq+bLP1jiuupdlPkW/ksLGE9SBLp+q" +
        "lN32tVr5o1Ah94oKxtg/83mYfrRqZvjUE9EWEf9QR8wDPvXh6td463PELqDmgQcBmeq2B41b1wbTVy6J10JB5DjErB81gDoo" +
        "EYRh8eHmIK31VzsiJg9EDsbu4eSTbo8HQKBVc2n23k0R6wORw8noMbBfbBwBAPjKHWj52SMR6wORw8moQ2zHs+JFELRVXVp6" +
        "siVifSByOFkxi4kB9Ad/EcTOty983Faa7YvI4WHYHiffrfmLEPb6f/i4rU5dXROxPhA5PJRrgK949ff3RawPRI4MyjXgzJ0b" +
        "fNxWvZ/fRawPRI4MyjXAV7033vZErA9EjgyOZwA9g3Obd+3HkYuXP77ycVs9/vRBxPrQ5KCxzFzvinFmUNwA38pUQd0Xz8V4" +
        "PRQzgFa+6qLawcftoJgB81v3+ftVTvRI8HE7KGYAfSOruqge8HE7KGYAsf3xPX/Pyog6x4nLF8SYHRQ3gKBHgVfiItXbR5Ec" +
        "VJwDJ08cz4AsEP07IkcO5RmA6N8ROXIoxwBE/47IEUA5BiD6d0SOAMoxwNclavp3RI4AyjEAcYKDyBFAOQYgqjciRwDlGICo" +
        "3ogcAeANQFRvRI5A9AbknQHcfvOaj9tq9/cvEetDk6PAGUAanQG+ylwFKc4A0oQbUKMzgDThBtToDCBNuAE1OgNIE24AUZMz" +
        "gDQ6A4isMwBN9fZRJIfyDCCN3oAsfJ8Smv4dkUMB1gBE/47IoQBrAKJ/R+RQgDUA0b8jcigYGgC4IIXo3xE5lAwNoKsi8kUV" +
        "iBMcRA4VtPDJI2BvhcsABdSEuKSp3ogcKuhOtFVyRVYGKPCtHvUNPNYHIocKuhw2Usd8FgFKeKdIW1fboCByhGH6Uas1kTLg" +
        "+PeEaaAHZwXU0EyuXRQxeSByhMHvC9OlQRFUY+hqoBC5wgPrSDvu8akn+ld2gXP1DwRoiqoNvyXuUifekP9YA+hG/JHK7xMF" +
        "1c0EO/mFST7VbIG+JJ089APKkJV3yf4+OH4qk44F77ILnkbJlfqNsfhdEf2+edTnlyHaFcmnBT0iFaLZ0G71v32A6KreqVCQ" +
        "AAAAAElFTkSuQmCC";
}

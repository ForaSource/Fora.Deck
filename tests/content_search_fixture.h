#ifndef FORADECK_CONTENT_SEARCH_FIXTURE_H
#define FORADECK_CONTENT_SEARCH_FIXTURE_H

#include <filesystem>
#include <QDir>
#include <QFileInfo>

// Some headless font backends turn QPdfWriter text into outlines. Use the same searchable
// text layer and page boundaries on all platforms, including Windows without installed fonts.
inline QByteArray search_test_pdf(const char *cover = "(Cover) Tj") {
    QByteArray pdf = "%PDF-1.4\n";
    QByteArray offsets = "0000000000 65535 f \n";
    int number = 1;
    const auto object = [&](const QByteArray &body) {
        offsets += QByteArray::number(pdf.size()).rightJustified(10, '0') + " 00000 n \n";
        pdf += QByteArray::number(number++) + " 0 obj\n" + body + "\nendobj\n";
    };
    object("<< /Type /Catalog /Pages 2 0 R >>");
    object("<< /Type /Pages /Kids [4 0 R 6 0 R 8 0 R] /Count 3 /MediaBox [0 0 595 842] "
           "/Resources << /Font << /F1 3 0 R >> >> >>");
    object("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    for (const QByteArray text : {cover, "(Red orchard) Tj", "(Green orchard) Tj 0 -60 Td (Lemon orchard) Tj"}) {
        object("<< /Type /Page /Parent 2 0 R /Contents " + QByteArray::number(number + 1) + " 0 R >>");
        const auto stream = "BT /F1 16 Tf 48 746 Td " + text + " ET\n";
        object("<< /Length " + QByteArray::number(stream.size()) + " >>\nstream\n" + stream + "endstream");
    }
    const auto index = QByteArray::number(pdf.size());
    const auto count = QByteArray::number(number);
    return pdf + "xref\n0 " + count + '\n' + offsets + "trailer\n<< /Size " + count + " /Root 1 0 R >>\nstartxref\n" +
           index + "\n%%EOF\n";
}

// Tests use an explicitly supplied offline model. Do not fetch weights in CI.
inline bool install_test_model(const QString &fixture, const QString &folder) {
    if (!QDir().mkpath(folder))
        return false;
    for (const auto *name : {"tokenizer.json", "text_model.onnx", "vision_model.onnx"}) {
        const auto from = fixture + "/model/" + name;
        const auto to = folder + '/' + name;
        std::error_code error;
        std::filesystem::create_hard_link(QFileInfo(from).filesystemFilePath(), QFileInfo(to).filesystemFilePath(),
                                          error);
        if (error && !QFile::copy(from, to))
            return false;
    }
    return true;
}
#endif

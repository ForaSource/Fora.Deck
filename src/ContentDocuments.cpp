#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QMutex>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStringDecoder>
#include <QXmlStreamReader>
#ifdef FORADECK_PDFIUM_LIBRARY
#include <fpdf_text.h>
#include <fpdfview.h>
#include <miniz.h>
#endif

#include "ContentDocuments.h"
#include "ContentModels.h"

namespace {
constexpr int mib = 1024 * 1024;
constexpr int max_characters = 2 * mib;
using cancellation = std::function<bool()>;
const QSet<QString> plain_types = {"txt", "md", "markdown", "csv", "tsv", "srt", "vtt"};
const QSet<QString> office_types = {"docx", "pptx", "xlsx", "odt", "ods", "odp", "odg", "epub"};

QString plain_text(const QByteArray &input, bool markdown) {
    const auto encoding = QStringConverter::encodingForData(input).value_or(QStringConverter::Utf8);
    QStringDecoder decoder(encoding, QStringConverter::Flag::Stateless);
    QString result = decoder(input);
    if (decoder.hasError() || result.size() > max_characters)
        return {};
    for (const auto ch : std::as_const(result))
        if (ch.category() == QChar::Other_Control && !ch.isSpace())
            return {};
    // Reject common source scripts and program data even when given a text suffix.
    const auto first = result.left(512).trimmed();
    for (const auto &marker :
         {"#!", "#include ", "<?php", "@echo off", "<?xml", "<script", "%PDF-", "MZ", "SQLite format 3"})
        if (first.startsWith(QLatin1String(marker), Qt::CaseInsensitive))
            return {};
    if (markdown) {
        QString marker;
        QString prose;
        for (auto line : QStringView(result).split('\n')) {
            const auto part = line.trimmed();
            if (marker.isEmpty() && (part.startsWith(QString(3, '\x60')) || part.startsWith(u"~~~")))
                marker = part.left(3).toString();
            else if (!marker.isEmpty()) {
                if (part.startsWith(marker))
                    marker.clear();
            } else
                prose.append(line);
            prose.append('\n');
        }
        return prose;
    }
    return result;
}

QString rich_text(const QByteArray &input) {
    if (!input.startsWith("{\\rtf") || input.contains('\0'))
        return {};
    // Read visible runs only. Never process objects, field instructions, or embedded binary payloads.
    QString result;
    QList<QPair<bool, int>> parents;
    bool skip = false;
    int fallback_length = 1;
    int fallback = 0;
    const bool russian = input.first(qMin<qsizetype>(256, input.size())).contains("\\ansicpg1251");
    const auto append = [&](uchar ch) {
        if (fallback > 0) {
            --fallback;
            return;
        }
        if (!skip)
            result += russian && ch >= 192 ? QChar(0x410 + ch - 192) : QChar::fromLatin1(static_cast<char>(ch));
    };
    for (qsizetype i = 0; i < input.size() && result.size() < max_characters; ++i) {
        const auto ch = input.at(i);
        if (ch == '{') {
            if (parents.size() >= 128)
                return {};
            parents.append({skip, fallback_length});
            fallback = 0;
        } else if (ch == '}') {
            if (parents.isEmpty())
                return {};
            const auto parent = parents.takeLast();
            skip = parent.first;
            fallback_length = parent.second;
            fallback = 0;
        } else if (ch == '\\' && i + 1 < input.size()) {
            ++i;
            if (input[i] == '*')
                skip = true;
            else if (input[i] == '\'' && i + 2 < input.size()) {
                bool ok = false;
                const auto code = input.mid(i + 1, 2).toUInt(&ok, 16);
                if (!ok)
                    return {};
                append(static_cast<uchar>(code));
                i += 2;
            } else if (!QChar::fromLatin1(input[i]).isLetter())
                append(input[i]);
            else {
                const auto start = i;
                while (i < input.size() && QChar::fromLatin1(input[i]).isLetter())
                    ++i;
                const auto word = input.mid(start, i - start);
                const auto number = i;
                if (i < input.size() && input[i] == '-')
                    ++i;
                while (i < input.size() && input[i] >= '0' && input[i] <= '9')
                    ++i;
                if (word == "bin")
                    return {};
                if (word == "fonttbl" || word == "colortbl" || word == "stylesheet" || word == "info" ||
                    word == "pict" || word == "object" || word == "fldinst" || word == "v")
                    skip = true;
                if (!skip && (word == "par" || word == "line" || word == "tab"))
                    result += word == "tab" ? ' ' : '\n';
                if (!skip && (word == "u" || word == "uc")) {
                    bool ok = false;
                    const auto value = input.mid(number, i - number).toInt(&ok);
                    if (!ok || value < -32768 || value > 65535)
                        return {};
                    if (word == "uc") {
                        if (value < 0 || value > 16)
                            return {};
                        fallback_length = value;
                    } else {
                        // RTF writers may follow a Unicode unit with a question mark or a hex-escaped byte.
                        result += QChar(static_cast<ushort>(value));
                        fallback = fallback_length;
                    }
                }
                if (i >= input.size() || input[i] != ' ')
                    --i;
            }
        } else if (ch != '\r' && ch != '\n')
            append(ch);
    }
    return parents.isEmpty() ? result : QString{};
}

#ifdef FORADECK_PDFIUM_LIBRARY
bool text_member(const QString &type, const QString &name) {
    if (type == "docx")
        return name == "word/document.xml" || name == "word/footnotes.xml" || name == "word/endnotes.xml" ||
               ((name.startsWith("word/header") || name.startsWith("word/footer")) && name.endsWith(".xml"));
    if (type == "pptx")
        return name.startsWith("ppt/slides/slide") && name.endsWith(".xml");
    if (type == "xlsx")
        return name == "xl/sharedStrings.xml" || (name.startsWith("xl/worksheets/sheet") && name.endsWith(".xml"));
    if (type == "epub")
        return name.endsWith(".xhtml") || name.endsWith(".html") || name.endsWith(".htm");
    return name == "content.xml";
}

bool append_xml(QString &text, const QByteArray &xml, const cancellation &cancelled) {
    QXmlStreamReader stream(xml);
    stream.setEntityExpansionLimit(1024);
    int depth = 0;
    int ignore = 0;
    while (!stream.atEnd()) {
        stream.readNext();
        if (stream.isDTD() || stream.isEntityReference() || cancelled())
            return false;
        const auto name = stream.name();
        if (stream.isStartElement()) {
            if (++depth > 128)
                return false;
            if (!ignore &&
                (name == u"script" || name == u"style" || name == u"code" || name == u"pre" || name == u"binary-data" ||
                 name == u"instrText" || name == u"f" || name == u"del" || name == u"object"))
                ignore = depth;
            if (!ignore && (name == u"br" || name == u"tab" || name == u"line-break" || name == u"s"))
                text += ' ';
        } else if (stream.isEndElement()) {
            if (ignore == depth)
                ignore = 0;
            if (!ignore && (name == u"p" || name == u"h" || name == u"si" || name == u"c" || name == u"tr" ||
                            name == u"td" || name == u"li" || name == u"div" || name.startsWith(u"h")))
                text += '\n';
            --depth;
        } else if (!ignore && stream.isCharacters() && !stream.isWhitespace())
            text.append(stream.text());
        if (text.size() > max_characters)
            return false;
    }
    text += ' ';
    return !stream.hasError();
}

QString office_text(const QByteArray &input, const QString &extension, const cancellation &cancelled) {
    if (!input.startsWith("PK\x03\x04"))
        return {};
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, input.constData(), input.size(), MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
        return {};
    const auto cleanup = qScopeGuard([&] { mz_zip_reader_end(&zip); });
    const auto count = mz_zip_reader_get_num_files(&zip);
    if (count > 4096)
        return {};
    QString result;
    quint64 remaining = 32 * mib;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat stat{};
        if (cancelled() || !mz_zip_reader_file_stat(&zip, i, &stat))
            return {};
        const auto name = QString::fromUtf8(stat.m_filename);
        if (!text_member(extension, name) || !stat.m_uncomp_size)
            continue;
        if (stat.m_is_encrypted || stat.m_uncomp_size > remaining || stat.m_uncomp_size > 16 * mib)
            return {};
        remaining -= stat.m_uncomp_size;
        QByteArray xml(static_cast<qsizetype>(stat.m_uncomp_size), Qt::Uninitialized);
        if (!mz_zip_reader_extract_to_mem(&zip, i, xml.data(), xml.size(), 0) || !append_xml(result, xml, cancelled))
            return {};
    }
    return result;
}

// The PDF library has process-wide state. Serialize callers and do not initialize scripting or forms.
class PdfText {
    QLibrary library{ContentModels::library_path(FORADECK_PDFIUM_LIBRARY)};
    template <typename T> T symbol(const char *name) { return reinterpret_cast<T>(library.resolve(name)); }
    decltype(&FPDF_InitLibrary) init = symbol<decltype(init)>("FPDF_InitLibrary");
    decltype(&FPDF_DestroyLibrary) destroy = symbol<decltype(destroy)>("FPDF_DestroyLibrary");
    decltype(&FPDF_LoadMemDocument64) load = symbol<decltype(load)>("FPDF_LoadMemDocument64");
    decltype(&FPDF_CloseDocument) close = symbol<decltype(close)>("FPDF_CloseDocument");
    decltype(&FPDF_GetPageCount) pages = symbol<decltype(pages)>("FPDF_GetPageCount");
    decltype(&FPDF_LoadPage) open_page = symbol<decltype(open_page)>("FPDF_LoadPage");
    decltype(&FPDF_ClosePage) close_page = symbol<decltype(close_page)>("FPDF_ClosePage");
    decltype(&FPDFText_LoadPage) open_text = symbol<decltype(open_text)>("FPDFText_LoadPage");
    decltype(&FPDFText_ClosePage) close_text = symbol<decltype(close_text)>("FPDFText_ClosePage");
    decltype(&FPDFText_CountChars) characters = symbol<decltype(characters)>("FPDFText_CountChars");
    decltype(&FPDFText_GetText) read = symbol<decltype(read)>("FPDFText_GetText");
    bool ready = init && destroy && load && close && pages && open_page && close_page && open_text && close_text &&
                 characters && read;
    QMutex mutex;

public:
    PdfText() {
        if (ready)
            init();
    }
    ~PdfText() {
        if (ready)
            destroy();
    }
    QString extract(const QByteArray &bytes, const cancellation &cancelled) {
        const QMutexLocker lock(&mutex);
        if (!ready || cancelled())
            return {};
        const auto document = load(bytes.constData(), bytes.size(), nullptr);
        if (!document)
            return {};
        const auto release = qScopeGuard([&] { close(document); });
        const int count = pages(document);
        if (count > 512)
            return {};
        QString result;
        for (int i = 0; i < count && !cancelled(); ++i) {
            if (i)
                result += '\f';
            const auto page = open_page(document, i);
            if (!page)
                continue;
            const auto done = qScopeGuard([&] { close_page(page); });
            const auto text = open_text(page);
            if (!text)
                continue;
            const auto finish = qScopeGuard([&] { close_text(text); });
            const auto length = characters(text);
            if (length <= 0)
                continue;
            if (length > max_characters - result.size())
                return {};
            QVector<unsigned short> buffer(length + 1);
            const int copied = read(text, 0, length, buffer.data());
            if (copied > 1 && copied <= buffer.size()) {
                result += QString::fromUtf16(reinterpret_cast<const char16_t *>(buffer.constData()), copied - 1);
                result += ' ';
            }
        }
        return result;
    }
};
#endif
}

bool content_documents::supported(const QString &extension) {
    if (plain_types.contains(extension) || extension == "rtf")
        return true;
#ifdef FORADECK_PDFIUM_LIBRARY
    return office_types.contains(extension) || extension == "pdf";
#else
    return false;
#endif
}

QString content_documents::extract(const QString &path, const cancellation &cancelled) {
    const auto extension = QFileInfo(path).suffix().toLower();
    if (!supported(extension) || cancelled())
        return {};
    QFile file(path);
    const auto limit = (plain_types.contains(extension) || extension == "rtf") ? 8 * mib : 64 * mib;
    if (file.size() <= 0 || file.size() > limit || !file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.read(limit + 1);
    if (bytes.size() > limit || bytes.size() != file.size() || cancelled())
        return {};
    if (plain_types.contains(extension))
        return plain_text(bytes, extension == "md" || extension == "markdown")
            .replace("\r\n", "\n")
            .replace('\r', '\n');
    if (extension == "rtf")
        return rich_text(bytes);
#ifdef FORADECK_PDFIUM_LIBRARY
    if (extension == "pdf" && bytes.startsWith("%PDF-")) {
        static PdfText reader;
        return reader.extract(bytes, cancelled);
    }
    if (office_types.contains(extension))
        return office_text(bytes, extension, cancelled);
#endif
    return {};
}

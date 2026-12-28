#include <cmath>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLibrary>
#include <QMap>
#include <QMutex>
#include <QPainter>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStringDecoder>
#include <QXmlStreamReader>
#ifdef FORADECK_PDFIUM_LIBRARY
#include <fpdf_searchex.h>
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

QByteArray read_document(const QString &path, int limit, const cancellation &cancelled) {
    QFile file(path);
    if (cancelled() || !QFileInfo(file).isFile() || file.size() <= 0 || file.size() > limit ||
        !file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.read(limit + 1);
    if (bytes.size() > limit || bytes.size() != file.size() || cancelled())
        return {};
    return bytes;
}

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
    QString result = QStringLiteral("");
    struct formatting {
        bool skip = false;
        bool hidden = false;
        int fallback_length = 1;
    };
    QList<formatting> parents;
    formatting state;
    int fallback = 0;
    const bool russian = input.first(qMin<qsizetype>(256, input.size())).contains("\\ansicpg1251");
    const auto append = [&](uchar ch) {
        if (fallback > 0) {
            --fallback;
            return;
        }
        if (state.skip || state.hidden)
            return;
        if (russian && (ch == 0xa8 || ch == 0xb8))
            result += ch == 0xa8 ? QChar(0x401) : QChar(0x451);
        else
            result += russian && ch >= 192 ? QChar(0x410 + ch - 192) : QChar::fromLatin1(static_cast<char>(ch));
    };
    for (qsizetype i = 0; i < input.size() && result.size() < max_characters; ++i) {
        const auto ch = input.at(i);
        if (ch == '{') {
            if (parents.size() >= 128)
                return {};
            parents.append(state);
            fallback = 0;
        } else if (ch == '}') {
            if (parents.isEmpty())
                return {};
            state = parents.takeLast();
            fallback = 0;
        } else if (ch == '\\' && i + 1 < input.size()) {
            ++i;
            if (input[i] == '*')
                state.skip = true;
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
                    word == "pict" || word == "object" || word == "fldinst")
                    state.skip = true;
                if (word == "v") {
                    bool ok = false;
                    const auto value = input.mid(number, i - number).toInt(&ok);
                    state.hidden = !ok || value != 0;
                }
                if (!state.skip && !state.hidden && (word == "par" || word == "line" || word == "tab"))
                    result += word == "tab" ? ' ' : '\n';
                if (!state.skip && !state.hidden && (word == "u" || word == "uc")) {
                    bool ok = false;
                    const auto value = input.mid(number, i - number).toInt(&ok);
                    if (!ok || value < -32768 || value > 65535)
                        return {};
                    if (word == "uc") {
                        if (value < 0 || value > 16)
                            return {};
                        state.fallback_length = value;
                    } else {
                        // RTF writers may follow a Unicode unit with a question mark or a hex-escaped byte.
                        result += QChar(static_cast<ushort>(value));
                        fallback = state.fallback_length;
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
        return name == "xl/sharedStrings.xml" || name == "xl/workbook.xml" || name == "xl/_rels/workbook.xml.rels" ||
               (name.startsWith("xl/worksheets/") && name.endsWith(".xml"));
    if (type == "epub")
        return name.endsWith(".xhtml") || name.endsWith(".html") || name.endsWith(".htm");
    return name == "content.xml";
}

template <typename Visitor> bool read_xml(const QByteArray &xml, const cancellation &cancelled, const Visitor &visit) {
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
                 name == u"instrText" || name == u"f" || name == u"del" || name == u"object" || name == u"rPh"))
                ignore = depth;
        }
        if (!ignore && !visit(stream))
            return false;
        if (stream.isEndElement()) {
            if (ignore == depth)
                ignore = 0;
            --depth;
        }
    }
    return !stream.hasError();
}

bool append_xml(QString &text, const QByteArray &xml, bool html, const cancellation &cancelled) {
    QList<bool> preserve{false};
    int runs = 0;
    return read_xml(xml, cancelled, [&](const QXmlStreamReader &stream) {
        const auto name = stream.name();
        if (stream.isStartElement()) {
            const auto space = stream.attributes().value("xml:space");
            preserve.append(space == u"preserve" || (space != u"default" && preserve.constLast()));
            if (name == u"t")
                ++runs;
            if (name == u"br" || name == u"tab" || name == u"line-break" || name == u"s")
                text += ' ';
        } else if (stream.isEndElement()) {
            preserve.removeLast();
            if (name == u"t")
                --runs;
            if (name == u"p" || name == u"h" || name == u"tr" || name == u"td" || name == u"li" || name == u"div" ||
                name.startsWith(u"h"))
                text += '\n';
        } else if (stream.isCharacters()) {
            // A standalone Word text run can contain only a space. In XHTML the whitespace
            // between inline elements is visible, while indentation between blocks collapses.
            if (!stream.isWhitespace() || runs || preserve.constLast())
                text.append(stream.text());
            else if (html && !text.isEmpty() && !text.back().isSpace())
                text += ' ';
        }
        return text.size() <= max_characters;
    });
}

QString spreadsheet_text(const QMap<QString, QByteArray> &parts, const cancellation &cancelled) {
    QStringList sheets;
    if (parts.contains("xl/workbook.xml") && parts.contains("xl/_rels/workbook.xml.rels")) {
        QHash<QString, QString> targets;
        if (!read_xml(parts.value("xl/_rels/workbook.xml.rels"), cancelled, [&](const QXmlStreamReader &stream) {
                if (stream.isStartElement() && stream.name() == u"Relationship") {
                    const auto attributes = stream.attributes();
                    if (attributes.value("TargetMode") == u"External")
                        return true;
                    auto path = attributes.value("Target").toString();
                    path = QDir::cleanPath(path.startsWith('/') ? path.mid(1) : "xl/" + path);
                    if (path.startsWith("xl/worksheets/") && parts.contains(path))
                        targets.insert(attributes.value("Id").toString(), path);
                }
                return targets.size() <= parts.size();
            }))
            return {};
        if (!read_xml(parts.value("xl/workbook.xml"), cancelled, [&](const QXmlStreamReader &stream) {
                if (stream.isStartElement() && stream.name() == u"sheet")
                    for (const auto &attribute : stream.attributes())
                        if (attribute.name() == u"id") {
                            const auto path = targets.take(attribute.value().toString());
                            if (!path.isEmpty())
                                sheets.append(path);
                        }
                return true;
            }))
            return {};
    } else {
        // Some exporters omit workbook relationships. Never rely on the order of ZIP entries.
        for (auto part = parts.cbegin(); part != parts.cend(); ++part)
            if (part.key().startsWith("xl/worksheets/"))
                sheets.append(part.key());
    }

    // A valid empty sheet has no searchable cells. A null result is reserved for extraction failures.
    if (sheets.isEmpty())
        return {};
    QString result = QStringLiteral("");
    QStringList strings;
    qsizetype dictionary_size = 0;
    const auto read_cells = [&](const QByteArray &xml, bool dictionary) {
        const QStringView item = dictionary ? u"si" : u"c";
        QString type, value;
        bool active = false;
        bool capture = false;
        return read_xml(xml, cancelled, [&](const QXmlStreamReader &stream) {
            const auto name = stream.name();
            if (stream.isStartElement()) {
                if (name == item) {
                    active = true;
                    type = stream.attributes().value("t").toString();
                    value.clear();
                }
                if (active && name == (dictionary || type == "inlineStr" ? u"t" : u"v"))
                    capture = true;
            } else if (stream.isCharacters() && capture) {
                value.append(stream.text());
                if (value.size() > max_characters)
                    return false;
            } else if (stream.isEndElement()) {
                if (name == u"t" || name == u"v")
                    capture = false;
                if (name != item)
                    return true;
                active = false;
                if (dictionary) {
                    dictionary_size += value.size() + 1;
                    if (dictionary_size > max_characters)
                        return false;
                    strings.append(value);
                } else if (!value.isEmpty()) {
                    if (type == "s") {
                        bool ok = false;
                        const auto index = value.toInt(&ok);
                        if (!ok || index < 0 || index >= strings.size())
                            return false;
                        value = strings.at(index);
                    } else if (type == "b") {
                        value = value == "1" || value == "true" ? "TRUE" : "FALSE";
                    }
                    result += value;
                    result += '\n';
                }
            }
            return result.size() <= max_characters;
        });
    };
    if (parts.contains("xl/sharedStrings.xml") && !read_cells(parts.value("xl/sharedStrings.xml"), true))
        return {};
    for (const auto &sheet : std::as_const(sheets))
        if (!read_cells(parts.value(sheet), false))
            return {};
    return result;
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
    QMap<QString, QByteArray> spreadsheet;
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
        if (!mz_zip_reader_extract_to_mem(&zip, i, xml.data(), xml.size(), 0))
            return {};
        if (extension == "xlsx")
            spreadsheet.insert(name, std::move(xml));
        else {
            if (!append_xml(result, xml, extension == "epub", cancelled) || result.size() >= max_characters)
                return {};
            result += ' ';
        }
    }
    return extension == "xlsx" ? spreadsheet_text(spreadsheet, cancelled) : result;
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
    decltype(&FPDF_GetPageWidthF) page_width = symbol<decltype(page_width)>("FPDF_GetPageWidthF");
    decltype(&FPDF_GetPageHeightF) page_height = symbol<decltype(page_height)>("FPDF_GetPageHeightF");
    decltype(&FPDFBitmap_CreateEx) bitmap = symbol<decltype(bitmap)>("FPDFBitmap_CreateEx");
    decltype(&FPDFBitmap_Destroy) destroy_bitmap = symbol<decltype(destroy_bitmap)>("FPDFBitmap_Destroy");
    decltype(&FPDF_RenderPageBitmap) render = symbol<decltype(render)>("FPDF_RenderPageBitmap");
    decltype(&FPDF_PageToDevice) map = symbol<decltype(map)>("FPDF_PageToDevice");
    decltype(&FPDFText_GetCharIndexFromTextIndex) character_index =
        symbol<decltype(character_index)>("FPDFText_GetCharIndexFromTextIndex");
    decltype(&FPDFText_CountRects) rectangles = symbol<decltype(rectangles)>("FPDFText_CountRects");
    decltype(&FPDFText_GetRect) bounds = symbol<decltype(bounds)>("FPDFText_GetRect");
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

    content_documents::pdf_page preview(const QByteArray &bytes, const QVector<content_documents::pdf_match> &matches,
                                        int selected, int side, const cancellation &cancelled) {
        while (!mutex.tryLock(50))
            if (cancelled())
                return {};
        const auto unlock = qScopeGuard([&] { mutex.unlock(); });
        if (!ready || !page_width || !page_height || !bitmap || !destroy_bitmap || !render || !map ||
            !character_index || !rectangles || !bounds || cancelled())
            return {};
        const auto document = load(bytes.constData(), bytes.size(), nullptr);
        if (!document)
            return {};
        const auto release = qScopeGuard([&] { close(document); });
        const auto &hit = matches.at(selected);
        if (hit.page < 1 || hit.page > pages(document) || pages(document) > 512 || cancelled())
            return {};
        const auto page = open_page(document, hit.page - 1);
        if (!page)
            return {};
        const auto done = qScopeGuard([&] { close_page(page); });
        const double w = page_width(page);
        const double h = page_height(page);
        if (!std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0 || cancelled())
            return {};
        const int width = qMax(1, qRound(w / qMax(w, h) * side));
        const int height = qMax(1, qRound(h / qMax(w, h) * side));
        content_documents::pdf_page result;
        result.image = QImage(width, height, QImage::Format_RGBA8888);
        if (result.image.isNull())
            return {};
        result.image.fill(Qt::white);
        const auto target =
            bitmap(width, height, FPDFBitmap_BGRA, result.image.bits(), static_cast<int>(result.image.bytesPerLine()));
        if (!target)
            return {};
        const auto discard = qScopeGuard([&] { destroy_bitmap(target); });
        render(target, page, 0, 0, width, height, 0, FPDF_REVERSE_BYTE_ORDER);
        if (cancelled())
            return {};
        const auto text = open_text(page);
        if (!text)
            return result;
        const auto finish = qScopeGuard([&] { close_text(text); });
        const int count = characters(text);
        if (count < 1 || count > max_characters)
            return result;
        QVector<unsigned short> buffer(count + 1);
        const auto copied = read(text, 0, count, buffer.data());
        if (copied <= 1 || copied > buffer.size() || hit.start < 0 || hit.start >= copied - 1)
            return result;
        auto body = QString::fromUtf16(reinterpret_cast<const char16_t *>(buffer.constData()), copied - 1);
        int begin = qMax(0, hit.start - 192);
        int end = qMin(static_cast<int>(body.size()), hit.start + 576);
        if (begin && body.at(begin).isLowSurrogate())
            --begin;
        if (end < body.size() && body.at(end).isLowSurrogate())
            ++end;
        result.context = body.mid(begin, end - begin).replace('\r', ' ');
        QPainter painter(&result.image);
        for (int i = 0; i < matches.size(); ++i) {
            const auto &span = matches.at(i);
            if (span.page != hit.page || span.start < 0 || span.length <= 0 || span.length > body.size() - span.start)
                continue;
            if (cancelled())
                return {};
            if (span.start >= begin && span.start < end) {
                const QPair<int, int> range{span.start - begin, qMin(span.length, end - span.start)};
                if (i == selected)
                    result.highlights.prepend(range);
                else
                    result.highlights.append(range);
            }
            // FTS offsets are UTF-16 text indices. PDFium's internal list can include
            // additional generated characters, and a single phrase can span several lines.
            const auto first = character_index(text, span.start);
            const auto last = character_index(text, span.start + span.length - 1);
            if (first < 0 || last < first || last >= count)
                continue;
            const int covered = qMin(1024, rectangles(text, first, last - first + 1));
            for (int j = 0; j < covered; ++j) {
                double left, top, right, bottom;
                int x1, y1, x2, y2;
                if (!bounds(text, j, &left, &top, &right, &bottom) ||
                    !map(page, 0, 0, width, height, 0, left, top, &x1, &y1) ||
                    !map(page, 0, 0, width, height, 0, right, bottom, &x2, &y2))
                    continue;
                const QRect box(QPoint(qBound(0, qMin(x1, x2), width), qBound(0, qMin(y1, y2), height)),
                                QPoint(qBound(0, qMax(x1, x2), width), qBound(0, qMax(y1, y2), height)));
                painter.fillRect(box, i == selected ? QColor(255, 164, 0, 140) : QColor(255, 222, 42, 94));
                if (i == selected)
                    result.focus |= box;
            }
        }
        painter.end();
        return result;
    }
};

PdfText &pdf_reader() {
    static PdfText reader;
    return reader;
}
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
    const auto limit = (plain_types.contains(extension) || extension == "rtf") ? 8 * mib : 64 * mib;
    const auto bytes = read_document(path, limit, cancelled);
    if (bytes.isEmpty())
        return {};
    if (plain_types.contains(extension))
        return plain_text(bytes, extension == "md" || extension == "markdown")
            .replace("\r\n", "\n")
            .replace('\r', '\n');
    if (extension == "rtf")
        return rich_text(bytes);
#ifdef FORADECK_PDFIUM_LIBRARY
    if (extension == "pdf" && bytes.startsWith("%PDF-"))
        return pdf_reader().extract(bytes, cancelled);
    if (office_types.contains(extension))
        return office_text(bytes, extension, cancelled);
#endif
    return {};
}

content_documents::pdf_page content_documents::render_page(const QString &path, const QVector<pdf_match> &matches,
                                                           int selected, int maximum_side,
                                                           const cancellation &cancelled) {
#ifdef FORADECK_PDFIUM_LIBRARY
    if (selected < 0 || selected >= matches.size() || matches.size() > pdf_match_limit + 1 || maximum_side < 1 ||
        QFileInfo(path).suffix().toLower() != "pdf" || cancelled())
        return {};
    const auto bytes = read_document(path, 64 * mib, cancelled);
    if (!bytes.startsWith("%PDF-"))
        return {};
    return pdf_reader().preview(bytes, matches, selected, qMin(maximum_side, 2560), cancelled);
#else
    Q_UNUSED(path)
    Q_UNUSED(matches)
    Q_UNUSED(selected)
    Q_UNUSED(maximum_side)
    Q_UNUSED(cancelled)
    return {};
#endif
}

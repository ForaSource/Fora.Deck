#include <algorithm>
#include <cmath>
#include <limits>
#include <QCoreApplication>
#include <QDir>
#include <QStorageInfo>
#include <tuple>

#include "ContentModels.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "ProcessingSensors.h"

namespace model_catalog {
namespace {
QString tr(const char *text) {
    return QCoreApplication::translate("ModelCatalog", text);
}

constexpr qint64 mib = 1024LL * 1024;

pack whisper(const QString &variant, const QString &file, qint64 bytes, const QByteArray &digest, qint64 memory,
             const QString &note) {
    return {model_task::speech,
            "whisper-" + variant.toLower() + "-5359861c",
            "Whisper " + variant,
            "https://huggingface.co/ggerganov/whisper.cpp/resolve/",
            "5359861c739e955e79d9a303bcbc70fb988958b1",
            "MIT",
            "FP16 / FP32",
            {{file, file, bytes, digest, "GGML"}},
            memory,
            tr("Multilingual, including English and Russian"),
            note};
}
}

QVector<pack> packages() {
    // All files are shipped raw. A new revision gets its own id, even when the variant name is unchanged.
    QVector<pack> result{
        {model_task::visuals,
         legacy_vision,
         "SigLIP 2 Base 224",
         "https://huggingface.co/onnx-community/siglip2-base-patch16-224-ONNX/resolve/",
         "dedd1e35000301332db9d8d769b3c0f9d5af72ad",
         "Apache-2.0",
         "FP32",
         {{"tokenizer.json", "tokenizer.json", 34363039,
           "cb9140fae3ac5122c972d37adf83e1248471a38147ad76f8215c8872c6fd8322", "JSON"},
          {"vision_model.onnx", "onnx/vision_model.onnx", 371807752,
           "c0573e3f4140c3a7c4e9cc5912bd6b26a033b46a6a8e8af26cbea262b163bcad", "ONNX"},
          {"text_model.onnx", "onnx/text_model.onnx", 1129469657,
           "baf12d941beabafafb14f7b4adb38dc15be18681b964a84410ec53d9d65e6293", "ONNX"}},
         2304 * mib,
         tr("Multilingual, including English and Russian"),
         tr("Looks for the scene as a whole. Very brief moments can be missed.")},
        whisper("Tiny", "ggml-tiny.bin", 77691713, "be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21",
                320 * mib, tr("Smallest download. Background noise and overlapping voices can reduce accuracy.")),
        whisper("Base", "ggml-base.bin", 147951465, "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe",
                448 * mib,
                tr("An intermediate option for everyday recordings. Check names and numbers against the audio.")),
        whisper("Small", "ggml-small.bin", 487601967,
                "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b", 960 * mib,
                tr("The largest speech model here. Allow more memory and time for long recordings."))};
    return result;
}

qint64 pack::bytes() const {
    qint64 total = 0;
    for (const auto &file : files) {
        if (file.bytes <= 0 || total > std::numeric_limits<qint64>::max() - file.bytes)
            return -1;
        total += file.bytes;
    }
    return total;
}

machine inspect(const QString &profile) {
    const auto hardware = processing_budget::inspect_hardware();
    const auto &load = hardware.load;
    QDir directory(profile);
    while (!directory.exists() && directory.cdUp()) {
    }
    const auto disk = QStorageInfo(directory);
    return {hardware.processor,
            hardware.architecture,
            hardware.instructions,
            hardware.cores,
            load.processors,
            load.free_ram,
            load.total_ram,
            disk.isReadOnly() ? 0 : disk.bytesAvailable(),
            load.adapter,
            load.free_vram,
            ContentWorker::runtime_ready(),
            content_speech::runtime_available(),
            content_video::available()};
}

assessment assess(const pack &model, const machine &hardware, bool installed) {
    // Existing versions already occupy space. Allow a full independent copy plus a safety margin.
    const auto bytes = model.bytes();
    if (bytes <= 0 || bytes > std::numeric_limits<qint64>::max() - 64 * mib)
        return {false, false, tr("This package has an invalid size.")};
    const auto disk = installed ? 0 : bytes + 64 * mib;
    const auto blocked = [disk](const QString &reason) { return assessment{false, false, reason, disk}; };
    if (model.task == model_task::speech) {
        if (!hardware.whisper || !hardware.video)
            return blocked(tr("Install FFmpeg and whisper-cli, then restart Fora.Deck."));
    } else {
        if (!hardware.onnx)
            return blocked(tr("This build needs a working ONNX Runtime for the CPU."));
        if (hardware.architecture != "x86_64" || !hardware.instructions.contains("SSE2"))
            return blocked(tr("This package requires a 64-bit x86 processor with SSE2."));
    }
    if (disk && hardware.free_disk < disk)
        return blocked(hardware.free_disk < 0
                           ? tr("Could not check free disk space.")
                           : tr("Not enough disk space to keep the current version during installation."));
    const auto reserve = qMax<qint64>(512 * mib, hardware.total_ram / 8);
    const auto required = qMax(model.memory_bytes, model.observed.peak_ram);
    if ((hardware.free_ram >= 0 && hardware.free_ram - reserve < required) ||
        (hardware.total_ram > 0 && hardware.total_ram - reserve < required))
        return blocked(tr("Not enough free memory with space reserved for the system."));
    // Disk size and core count cannot predict accuracy or throughput on this computer.
    return {true, false,
            hardware.free_ram < 0
                ? tr("CPU supported. Available memory could not be measured.")
                : tr("Fits the available memory. No comparable benchmark is available for a recommendation."),
            disk};
}

QHash<QString, assessment> compare(const QVector<pack> &catalog, model_task task, const machine &hardware,
                                   const QSet<QString> &installed) {
    QHash<QString, assessment> results;
    QVector<const pack *> eligible;
    for (const auto &entry : catalog) {
        if (entry.task != task)
            continue;
        const auto fit = assess(entry, hardware, installed.contains(entry.id));
        results.insert(entry.id, fit);
        if (fit.compatible)
            eligible.append(&entry);
    }
    if (eligible.isEmpty() || hardware.free_ram < 0 || hardware.processor.isEmpty() || hardware.threads < 1)
        return results;
    const auto &reference = eligible.first()->observed;
    if (reference.workload.isEmpty() || reference.metric.isEmpty())
        return results;
    for (const auto *entry : std::as_const(eligible)) {
        const auto &run = entry->observed;
        if (run.workload != reference.workload || run.metric != reference.metric ||
            run.processor != hardware.processor || run.threads != hardware.threads || !std::isfinite(run.throughput) ||
            run.throughput <= 0 || !std::isfinite(run.quality) || run.quality < 0 || run.quality > 1 ||
            run.peak_ram <= 0)
            return results;
    }
    // Never invent a preference between a faster model and a more accurate one.
    // Break otherwise identical results by the smaller on-disk footprint.
    const auto best = *std::ranges::max_element(eligible, {}, [](const auto *model) {
        return std::tuple(model->observed.quality, model->observed.throughput, -model->bytes());
    });
    const auto speed = best->observed.throughput;
    const bool leads =
        std::ranges::none_of(eligible, [&](const auto *other) { return other->observed.throughput > speed; });
    for (const auto *entry : std::as_const(eligible)) {
        auto &fit = results[entry->id];
        fit.recommended = leads && best == entry;
        fit.explanation = fit.recommended ? tr("Best measured quality and speed for this processor.")
                                          : tr("Fits this PC. Compare speed and quality for your task.");
    }
    return results;
}

bool allowed_url(const QUrl &url) {
    static const QSet<QString> hosts{"huggingface.co",     "cdn-lfs.huggingface.co", "cdn-lfs.hf.co",
                                     "cdn-lfs-us-1.hf.co", "cdn-lfs-eu-1.hf.co",     "cas-bridge.xethub.hf.co"};
    return url.isValid() && url.scheme() == "https" && url.port(443) == 443 && url.userInfo().isEmpty() &&
           !url.hasFragment() && hosts.contains(url.host().toLower());
}

bool valid_range(const QByteArray &range, qint64 start, qint64 end, qint64 total) {
    return start >= 0 && start <= end && end < total &&
           range ==
               "bytes " + QByteArray::number(start) + '-' + QByteArray::number(end) + '/' + QByteArray::number(total);
}
}

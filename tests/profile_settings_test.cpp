#include <algorithm>
#include <initializer_list>
#include <limits>
#include <QDataStream>
#include <QKeySequence>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>
#include <utility>
#include <vector>

#include "ContentModels.h"
#include "Database.h"
#include "MetadataService.h"
#include "NtfsRecords.h"
#include "PathHelpers.h"
#include "ProcessingBudget.h"
#include "ProfileBackup.h"
#include "ProfileSettings.h"
#include "VolumeIndex.h"

namespace {
using service_protocol::bytes;
using service_protocol::Writer;
using packet_code = service_protocol::status;

Writer packet(const volume_index::request &scope, packet_code code) {
    Writer out;
    out.header(static_cast<std::uint32_t>(code));
    out.wide(scope.generation);
    return out;
}

struct sample_link {
    ntfs_records::view name;
    quint64 number;
};

bytes directory_packet(const volume_index::request &scope, ntfs_records::view path, quint64 object, quint64 parent,
                       std::initializer_list<sample_link> links = {}) {
    constexpr quint64 epoch = 116444736000000000ULL;
    auto out = packet(scope, packet_code::batch);
    out.text(path);
    out.wide(object);
    out.wide(parent);
    out.number(ntfs_records::directory);
    out.wide(epoch + 10000);
    out.wide(epoch + 50000);
    if (scope.quick_measure) {
        Writer directory_id;
        directory_id.wide(70);
        directory_id.wide(object);
        directory_id.wide(0);
        out.binary(directory_id.buffer());
        out.wide(512);
    }
    out.number(0);
    out.number(0);
    Writer entries;
    for (const auto &link : links) {
        entries.text(link.name);
        entries.wide(link.number);
        entries.number(0);
        entries.wide(120);
        entries.wide(epoch + 10000);
        entries.wide(epoch + 30000);
        entries.wide(epoch + 40000);
        if (scope.quick_measure) {
            entries.wide(0);
            entries.wide(4096);
        } else if (scope.selection == volume_index::purpose::space) {
            Writer identity;
            identity.wide(70);
            identity.wide(link.number);
            identity.wide(0);
            entries.binary(identity.buffer());
            entries.wide(4096);
            entries.number(2);
        }
    }
    out.binary(entries.buffer());
    return out.buffer();
}

bytes changed_parent(const volume_index::request &scope, ntfs_records::view path, bool subtree) {
    auto out = packet(scope, packet_code::dirty);
    out.text(path);
    out.number(subtree);
    return out.buffer();
}

bytes complete_packet(const volume_index::request &scope) {
    auto out = packet(scope, packet_code::complete);
    out.binary(bytes{1, 2, 3});
    out.wide(10);
    out.wide(20);
    out.wide(30);
    return out.buffer();
}

auto response(const volume_index::request &scope, std::initializer_list<bytes> packets, const QByteArray &cursor = {}) {
    return volume_index::detail::receive(
        scope, cursor, [&](const auto &, const auto &accept) { return std::ranges::all_of(packets, accept); });
}
}

class ProfileSettingsTest : public QObject {
    Q_OBJECT
private slots:
    void model_installation_requires_a_compatible_engine_and_room_for_the_download() {
        using namespace model_catalog;
        const auto catalog = packages();
        const auto visual = std::ranges::find(catalog, model_task::visuals, &pack::task);
        QVERIFY(visual != catalog.end());
        constexpr qint64 gib = 1024LL * 1024 * 1024;
        machine pc;
        pc.architecture = "x86_64";
        pc.instructions = {"SSE2", "AVX", "AVX2"};
        pc.cores = 8;
        pc.threads = 16;
        pc.total_ram = 32 * gib;
        pc.free_ram = 16 * gib;
        pc.free_disk = 32 * gib;
        pc.onnx = true;
        const auto available = assess(*visual, pc);
        QVERIFY2(available.compatible, qPrintable(available.explanation));
        QVERIFY(available.disk_required >= visual->bytes());

        auto limited = pc;
        // Even when the model alone just fits, the OS still needs free memory.
        limited.free_ram = visual->memory_bytes;
        const auto low_memory = assess(*visual, limited);
        QVERIFY(!low_memory.compatible);
        QVERIFY(!low_memory.recommended);
        QVERIFY(!low_memory.explanation.isEmpty());
        limited.free_ram = -1;
        QVERIFY(!assess(*visual, limited).recommended);

        limited = pc;
        limited.adapter = "Discrete GPU";
        limited.free_vram = 24 * gib;
        limited.onnx = false;
        const auto no_engine = assess(*visual, limited);
        QVERIFY(!no_engine.compatible);
        QVERIFY(!no_engine.recommended);
        QVERIFY(!no_engine.explanation.isEmpty());

        limited = pc;
        limited.instructions.clear();
        QVERIFY(!assess(*visual, limited).compatible);

        limited = pc;
        limited.free_disk = available.disk_required - 1;
        const auto low_disk = assess(*visual, limited);
        QVERIFY(!low_disk.compatible);
        QVERIFY(!low_disk.recommended);
        QVERIFY(!low_disk.explanation.isEmpty());
        QVERIFY(assess(*visual, limited, true).compatible);
        limited.free_disk = available.disk_required;
        QVERIFY(assess(*visual, limited).compatible);
    }

    void recommendations_require_comparable_quality_and_speed() {
        using namespace model_catalog;
        constexpr qint64 gib = 1024LL * 1024 * 1024;
        machine pc;
        pc.processor = "Fixture CPU";
        pc.threads = 8;
        pc.total_ram = pc.free_ram = pc.free_disk = 16 * gib;
        pc.whisper = pc.video = true;
        auto all = packages();
        all.removeIf([](const pack &model) { return model.task != model_task::speech; });
        QVERIFY(all.size() >= 2);
        all.resize(2);
        const auto recommended = [&](int i) {
            return compare(all, model_task::speech, pc, {}).value(all.at(i).id).recommended;
        };
        QVERIFY(!recommended(0));
        all[0].observed = {"fixture", pc.processor, pc.threads, "accuracy", 1.3, 0.8, gib, 0};
        QVERIFY(!recommended(0));
        all[1].observed = {"fixture", pc.processor, pc.threads, "accuracy", 1.4, 0.9, gib, 0};
        QVERIFY(recommended(1));
        QVERIFY(!recommended(0));
        all[1].observed.throughput = 1.1;
        QVERIFY(!recommended(0));
        QVERIFY(!recommended(1));
        all[1].observed.throughput = 1.4;
        all[1].observed.workload = "unrelated";
        QVERIFY(!recommended(1));
    }

    void model_download_requires_an_approved_origin_and_exact_range() {
        using namespace model_catalog;
        QVERIFY(allowed_url(QUrl("https://huggingface.co/example/model/resolve/revision/model.bin")));
        QVERIFY(allowed_url(QUrl("https://cas-bridge.xethub.hf.co/model.bin?download=true")));
        for (const auto *url : {"http://huggingface.co/model.bin", "https://huggingface.co.invalid/model.bin",
                                "https://user@huggingface.co/model.bin", "https://huggingface.co/model.bin#part",
                                "https://huggingface.co:8443/model.bin", "file:///model.bin"})
            QVERIFY2(!allowed_url(QUrl(url)), url);

        QVERIFY(valid_range("bytes 8-15/16", 8, 15, 16));
        QVERIFY(!valid_range("bytes 8-16/16", 8, 16, 16));
        QVERIFY(!valid_range("bytes 9-8/16", 9, 8, 16));
        for (const auto *range : {"bytes 0-15/16", "bytes 8-14/16", "bytes 8-15/17", "bytes 8-15/*",
                                  "bytes 8-15/16, 0-1/16", "bytes 8-15/18446744073709551616", ""})
            QVERIFY2(!valid_range(range, 8, 15, 16), range);
    }

    void processing_profile_keeps_custom_limits_local_and_validates_each_metric() {
        using namespace processing_budget;
        QTemporaryDir directory;
        QSettings settings(directory.filePath("profile.ini"), QSettings::IniFormat);
        QCOMPARE(read_preferences(settings).mode, profile::automatic);
        settings.setValue("content/load/profile", "custom");
        settings.setValue("content/load/cpu", "invalid");
        settings.setValue("content/load/ram", -2);
        settings.setValue("content/load/gpu", 0);
        settings.setValue("content/load/vram", 180);
        settings.setValue("content/load/disk_mib", 18);
        const auto loaded = read_preferences(settings);
        QCOMPARE(loaded.mode, profile::custom);
        QCOMPARE(loaded.custom.cpu, 10);
        QCOMPARE(loaded.custom.ram, 5);
        QCOMPARE(loaded.custom.gpu, 0);
        QCOMPARE(loaded.custom.vram, 90);
        QCOMPARE(loaded.custom.disk_mib, 18);
        settings.setValue("content/load/profile", "experimental");
        QCOMPARE(read_preferences(settings).mode, profile::automatic);
        QCOMPARE(read_preferences(settings).custom.disk_mib, 18);
    }

    void service_offers_follow_user_actions_and_profile() {
        using namespace metadata_service;
        for (const auto first : {entry::search, entry::drives}) {
            const auto other = first == entry::search ? entry::drives : entry::search;
            offer_queue queue;
            preferences saved;
            // Neither tray startup nor restoring the last section is an explicit action.
            QVERIFY(!queue.request(saved, first, false));
            QVERIFY(queue.request(saved, first, true));
            QVERIFY(!queue.request(saved, first, true));
            saved = queue.resolve(saved, false);
            offer_queue restarted;
            QVERIFY(!restarted.request(saved, first, true));
            QVERIFY(restarted.request(saved, other, true));
            saved = restarted.resolve(saved, false);
            QCOMPARE(saved.seen, 3u);
            preferences second_profile;
            QVERIFY(queue.request(second_profile, first, true));
            QVERIFY(!queue.request(second_profile, other, true));
            QCOMPARE(queue.resolve(second_profile, false).seen, 3u);
            QVERIFY(queue.request(second_profile, first, true));
            second_profile = queue.resolve(second_profile, true);
            QVERIFY(!queue.request(second_profile, other, true));
        }
    }

    void service_management_rechecks_permissions_and_transport() {
        using namespace metadata_service;
        availability probe{state::absent, true};
        int elevations = 0;
        int starts = 0;
        auto inspect = [&](bool start) {
            starts += start;
            return probe;
        };
        auto cancel = [&](action) {
            ++elevations;
            return outcome::cancelled;
        };
        QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::cancelled);
        QCOMPARE(elevations, 1);
        QCOMPARE(starts, 0);
        for (const auto installed :
             {state::stopped, state::incompatible, state::unavailable, state::access_denied, state::ready}) {
            probe.current = installed;
            QVERIFY(!offer(probe));
            QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::failed);
        }
        probe = {state::absent, false};
        QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::failed);
        QCOMPARE(manage(action::remove, inspect, cancel).operation, outcome::failed);
        QCOMPARE(elevations, 1);
        probe.verified_package = true;
        const auto installed = manage(action::install, inspect, [&](action) {
            probe = {state::unavailable, true, true};
            return outcome::success;
        });
        QCOMPARE(installed.operation, outcome::failed);
        QCOMPARE(starts, 1);
        probe = {state::incompatible, true, true, true};
        QCOMPARE(manage(action::update, inspect,
                        [&](action) {
                            probe = {state::ready, true, true, false, true};
                            return outcome::success;
                        })
                     .operation,
                 outcome::success);
        QCOMPARE(starts, 2);
        QCOMPARE(manage(action::remove, inspect,
                        [&](action) {
                            probe = {state::absent, true};
                            return outcome::success;
                        })
                     .operation,
                 outcome::success);
        QCOMPARE(starts, 2);
    }

    void local_service_install_requires_verified_artifacts_even_after_confirmation() {
        using namespace metadata_service;
        availability package;
        package.current = state::absent;
        package.local_build = true;
        package.package_expected = true;
        QVERIFY(!allowed(action::install, package));
        package.verified_package = true;
        QVERIFY(allowed(action::install, package));
        int changes = 0;
        const auto install = [&](action) {
            ++changes;
            return outcome::success;
        };
        // A replaced package must fail the second check before reaching Windows Installer.
        package.verified_package = false;
        package.package_unverified = true;
        auto inspect = [&](bool) { return package; };
        QCOMPARE(manage(action::install, inspect, install).operation, outcome::failed);
        QCOMPARE(changes, 0);
        package.verified_package = true;
        package.package_unverified = false;
        package.managed = package.matches_package = true;
        package.current = state::unavailable;
        QVERIFY(!allowed(action::install, package));
        QVERIFY(!allowed(action::update, package));
        QVERIFY(allowed(action::remove, package));
    }

    void service_client_does_not_elevate_after_another_profile_installs() {
        using namespace metadata_service;
        const availability before{state::absent, true};
        QVERIFY(offer(before));
        const availability shared{state::ready, true, true};
        int requests = 0;
        const auto result = manage(
            action::install, [&](bool) { return shared; },
            [&](action) {
                ++requests;
                return outcome::success;
            });
        QCOMPARE(requests, 0);
        QCOMPARE(result.after.current, state::ready);
        QVERIFY(!allowed(action::update, shared));
        QVERIFY(allowed(action::remove, shared));
        const availability incompatible{state::incompatible, true, true, true};
        QVERIFY(allowed(action::update, incompatible));
        QVERIFY(!allowed(action::install, incompatible));
    }

    void service_install_checks_the_registered_product_even_when_versions_match() {
        using namespace metadata_service;
        availability package;
        package.current = state::absent;
        package.compare_products({}, L"new", false);
        package.local_build = true;
        const auto inspect = [&](bool start) {
            if (!start)
                return package;
            auto installed = package;
            installed.current = state::ready;
            installed.compare_products(L"old", L"new", true);
            return installed;
        };
        const auto installed = manage(action::install, inspect, [](action) { return outcome::success; });
        QCOMPARE(installed.operation, outcome::failed);
        QVERIFY(installed.after.different_build);
        QVERIFY(!allowed(action::install, installed.after));
        QVERIFY(allowed(action::update, installed.after));
        QVERIFY(allowed(action::remove, installed.after));
        package.compare_products(L"new", L"new", true);
        QVERIFY(package.matches_package && !package.different_build);
        package.compare_products(L"old", L"new", false);
        QVERIFY(!package.matches_package && !package.different_build);
        package.compare_products(L"new", {}, true);
        QVERIFY(!package.verified_package && !package.different_build);
    }

    void service_update_replaces_only_a_verified_different_local_build() {
        using namespace metadata_service;
        constexpr auto local = [] {
            availability service;
            service.local_build = true;
            service.compare_products(L"installed", L"bundled", true);
            return service;
        }();
        static_assert(allowed(action::update, local));
        static_assert(!allowed(action::install, local));
        auto package = local;
        for (const auto status : {state::ready, state::stopped, state::incompatible, state::unavailable}) {
            package.current = status;
            QVERIFY(allowed(action::update, package));
            QVERIFY(!allowed(action::install, package));
        }

        int requests = 0;
        int starts = 0;
        const auto inspect = [&](bool start) {
            starts += start;
            return package;
        };
        const auto apply = [&](action operation) {
            ++requests;
            if (operation != action::update)
                return outcome::failed;
            package.compare_products(L"bundled", L"bundled", true);
            package.current = state::ready;
            return outcome::success;
        };
        const auto changed = manage(action::update, inspect, apply);
        QCOMPARE(changed.operation, outcome::success);
        QCOMPARE(requests, 1);
        QCOMPARE(starts, 1);
        QVERIFY(changed.after.matches_package);
        QVERIFY(!allowed(action::update, changed.after));

        // A timeout, another profile completing the update, or a replaced MSI cannot authorize a retry.
        package.current = state::unavailable;
        QCOMPARE(manage(action::update, inspect, apply).operation, outcome::failed);
        package.compare_products(L"installed", {}, true);
        QCOMPARE(manage(action::update, inspect, apply).operation, outcome::failed);
        package.compare_products(L"newer", L"bundled", false);
        QCOMPARE(manage(action::update, inspect, apply).operation, outcome::failed);
        package.compare_products(L"installed", L"bundled", true);
        package.local_build = false;
        QCOMPARE(manage(action::update, inspect, apply).operation, outcome::failed);
        QCOMPARE(requests, 1);
        QCOMPARE(starts, 1);

        package.local_build = true;
        const auto cancelled = manage(action::update, inspect, [](action) { return outcome::cancelled; });
        QCOMPARE(cancelled.operation, outcome::cancelled);
        QVERIFY(cancelled.after.different_build);
        QCOMPARE(starts, 1);
        package.current = state::ready;
        const auto unchanged = manage(action::update, inspect, [](action) { return outcome::success; });
        QCOMPARE(unchanged.operation, outcome::failed);
        QVERIFY(unchanged.after.different_build);
    }

    void service_management_requires_verified_registration_after_changes() {
        using namespace metadata_service;
        availability machine{state::absent, true, true};
        QVERIFY(!offer(machine));
        QVERIFY(allowed(action::remove, machine));
        const auto inspect = [&](bool) { return machine; };
        const auto unchanged = [](action) { return outcome::success; };
        QCOMPARE(manage(action::remove, inspect, unchanged).operation, outcome::failed);
        machine = {state::ready, true, true, true};
        QCOMPARE(manage(action::update, inspect, unchanged).operation, outcome::failed);
        machine = {state::absent, true};
        const auto no_registration = manage(action::install, inspect, [&](action) {
            machine = {state::ready, true};
            return outcome::success;
        });
        QCOMPARE(no_registration.operation, outcome::failed);
        machine = {state::absent, true};
        bool attempted_start = false;
        const auto deferred = manage(
            action::install,
            [&](bool start) {
                attempted_start |= start;
                return machine;
            },
            [](action) { return outcome::restart_required; });
        QCOMPARE(deferred.operation, outcome::restart_required);
        QVERIFY(!attempted_start);
    }

    void service_protocol_fails_closed() {
        using namespace service_protocol;
        using metadata_service::handshake;
        using metadata_service::state;
        Writer reply;
        reply.header(static_cast<std::uint32_t>(status::ready));
        reply.number(metadata | journal);
        auto bytes = reply.buffer();
        QCOMPARE(handshake(bytes), state::ready);
        bytes[12] = capabilities;
        QCOMPARE(handshake(bytes), state::ready);
        bytes[12] = metadata;
        QCOMPARE(handshake(bytes), state::incompatible);
        bytes[4] = version + 1;
        QCOMPARE(handshake(bytes), state::incompatible);
        bytes[4] = version;
        bytes.resize(13);
        QCOMPARE(handshake(bytes), state::unavailable);
        Writer rejected;
        rejected.header(static_cast<std::uint32_t>(status::denied));
        QCOMPARE(handshake(rejected.buffer()), state::access_denied);
        rejected.number(0);
        QCOMPARE(handshake(rejected.buffer()), state::unavailable);
        QCOMPARE(handshake({}), state::incompatible);
        auto trailing = reply.buffer();
        trailing.push_back(1);
        QCOMPARE(handshake(trailing), state::unavailable);
        Writer malformed;
        malformed.number(frame_limit + 1);
        Reader input(malformed.buffer());
        QVERIFY(input.binary(frame_limit).empty());
        QVERIFY(!input.good());
    }

    void ntfs_records_are_bounded_and_paths_cannot_escape() {
        using namespace ntfs_records;
        static_assert(service_protocol::fits_snapshot(1000000, 100000));
        static_assert(!service_protocol::fits_snapshot(1000001, 0));
        static_assert(!service_protocol::fits_snapshot(0, 250001));
        // A V2 record with a one-character UTF-16 name, padded to the next eight-byte boundary.
        Writer row;
        row.wide(501);
        row.number(64);
        row.number(2);
        row.wide(7);
        row.wide(3);
        row.wide(500);
        row.wide(0);
        row.number(created);
        row.number(0);
        row.number(0);
        row.number(directory);
        row.number((60u << 16) | 2);
        row.number('a');
        std::vector<record> entries;
        const auto next = parse(row.buffer(), [&](record entry) {
            entries.push_back(std::move(entry));
            return true;
        });
        QVERIFY(next && *next == 501);
        QCOMPARE(entries.size(), 1u);
        QVERIFY(entries.front().name == u"a");
        QCOMPARE(entries.front().object, 7u);
        QCOMPARE(entries.front().parent, 3u);
        QCOMPARE(entries.front().usn, 500u);
        const auto accept = [](const record &) { return true; };
        for (const auto [offset, value] : {std::pair{8, 0}, {8, 80}, {12, 3}, {14, 1}, {64, 3}, {66, 64}}) {
            auto invalid = row.buffer();
            invalid.at(offset) = static_cast<std::uint8_t>(value);
            QVERIFY(!parse(invalid, accept));
        }
        auto short_row = row.buffer();
        short_row.pop_back();
        QVERIFY(!parse(short_row, accept));
        QVERIFY(!parse(row.buffer(), [](const record &) { return false; }));
        const folders tree{{7, {3, u"box"}}, {9, {7, u"child"}}, {10, {11, u"cycle"}}, {11, {10, u"loop"}}};
        const auto resolved = resolve(tree, 3, 9);
        QVERIFY(resolved && *resolved == u"box\\child");
        QVERIFY(!resolve(tree, 3, 10));
        QVERIFY(!resolve(tree, 1, 9));
        for (const auto invalid : {u"..", u"box\\..\\outside", u"a/b", u"x:stream", u"CON.txt", u"NUL", u"drive."})
            QVERIFY(!valid_relative(invalid));
        QVERIFY(valid_relative(u"папка\\урок.cpp"));
    }

    void ntfs_position_is_scoped_to_user_drive_root_and_journal() {
        using namespace ntfs_records;
        const journal_key key{service_protocol::purpose::names, 1, {1, 9}, u"first-volume", 77, 42, 100};
        const journal_window window{71, 2, 50};
        const auto checkpoint = key.encode(window);
        QVERIFY(key.resume(checkpoint, {71, 2, 99}) == 50);
        QVERIFY(!key.resume(checkpoint, {72, 2, 99}));
        QVERIFY(!key.resume(checkpoint, {71, 51, 99}));
        QVERIFY(!key.resume(checkpoint, {71, 2, 49}));
        for (int field = 0; field < 7; ++field) {
            auto different = key;
            switch (field) {
            case 0:
                different.sid = {2, 9};
                break;
            case 1:
                different.serial++;
                break;
            case 2:
                different.guid = u"replacement";
                break;
            case 3:
                different.root++;
                break;
            case 4:
                different.created++;
                break;
            case 5:
                different.depth++;
                break;
            case 6:
                different.selection = service_protocol::purpose::space;
                break;
            }
            QVERIFY(!different.resume(checkpoint, window));
        }
    }

    void ntfs_parent_updates_survive_moves_removals_replay_and_revocation() {
        using namespace ntfs_records;
        Changes range;
        const record first{5, 1, 80, created | 1, 0, {}};
        QVERIFY(range.include(first));
        QVERIFY(range.include(first));
        QCOMPARE(range.writes().size(), 1u);
        QVERIFY(range.writes().contains(5));
        QVERIFY(range.include({20, 2, 81, renamed_from, directory, u"old"}));
        QVERIFY(!range.complete());
        QVERIFY(!range.parents());
        QVERIFY(range.include({20, 3, 82, renamed_to, directory, u"new"}));
        QVERIFY(range.include({25, 4, 83, security, directory, u"locked"}));
        QVERIFY(range.include({26, 40, 84, removed, 0, {}}));
        QVERIFY(range.include({40, 41, 85, removed, directory, u"gone"}));
        QVERIFY(range.include({41, 4, 86, removed, directory, u"parent"}));
        const auto parents = range.parents();
        QVERIFY(parents);
        QCOMPARE(parents->size(), 4u);
        QVERIFY(!parents->at(1));
        QVERIFY(parents->at(2) && parents->at(3) && parents->at(4));
        QVERIFY(!range.include(first));
        Changes missing;
        QVERIFY(!missing.include({1, 4, 2, renamed_to, 0, {}}));
        Changes links;
        QVERIFY(!links.include({3, 2, 100, hard_link, 0, {}}));
    }

    void one_shot_measurement_cannot_supply_a_journal_position() {
        using namespace volume_index;
        request q{"F:/sample", purpose::space, -1, {}, 42, {}};
        q.quick_measure = true;
        auto block = packet(q, packet_code::packed);
        block.binary(directory_packet(q, u"", 1, 0, {{u"one", 3}}));
        block.binary(directory_packet(q, u"sub", 2, 1, {{u"alias", 3}, {u"second", 4}}));
        auto finish = packet(q, packet_code::measured);
        finish.wide(2);
        finish.wide(3);
        finish.wide(50);
        finish.wide(60);
        finish.wide(0);
        const auto data = response(q, {block.buffer(), finish.buffer()});
        QVERIFY(data && data->one_shot);
        QVERIFY(data->completion.cursor.isEmpty());
        QCOMPARE(data->completion.listing_ms, 50u);
        QCOMPARE(data->directories.size(), 2);
        const auto &folder = data->directories.first();
        QCOMPARE(folder.children, QStringList{"F:/sample/sub"});
        QCOMPARE(folder.allocated, 512);
        QCOMPARE(folder.identity.size(), 24);
        QCOMPARE(folder.files.size(), 1);
        QCOMPARE(folder.files.first().allocated, 4096);
        QCOMPARE(folder.files.first().links, 0);
        QCOMPARE(folder.files.first().identity, data->directories.last().files.first().identity);
        QVERIFY(!response(q, {block.buffer()}));
        QVERIFY(!response(q, {finish.buffer()}));
        QVERIFY(!response(q, {block.buffer(), complete_packet(q)}));
        QVERIFY(!response(q, {block.buffer(), changed_parent(q, u"", true), finish.buffer()}));
        QVERIFY(!response(q, {block.buffer(), finish.buffer(), finish.buffer()}));
        auto short_block = block.buffer();
        short_block.pop_back();
        QVERIFY(!response(q, {short_block, finish.buffer()}));
        auto wrong_count = finish.buffer();
        // Header, generation and folder count precede the file count.
        wrong_count[12 + 8 + 8] = 4;
        QVERIFY(!response(q, {block.buffer(), wrong_count}));
        auto wrong_generation = q;
        ++wrong_generation.generation;
        QVERIFY(!response(wrong_generation, {block.buffer(), finish.buffer()}));
        q.selection = purpose::names;
        QVERIFY(!response(q, {block.buffer(), finish.buffer()}));
        q.selection = purpose::space;
        q.quick_measure = false;
        const auto regular = directory_packet(q, u"", 1, 0, {{u"one", 3}});
        const auto journal = response(q, {regular, complete_packet(q)});
        QVERIFY(journal && !journal->one_shot && !journal->completion.cursor.isEmpty());
        QVERIFY(!response(q, {block.buffer(), finish.buffer()}));
        QVERIFY(!response(q, {finish.buffer()}, journal->completion.cursor));
        q.quick_measure = true;
        QVERIFY(!response(q, {block.buffer(), finish.buffer()}, journal->completion.cursor));
        int retries = 0;
        q.on_retry = [&] { ++retries; };
        Writer unsupported;
        unsupported.header(static_cast<std::uint32_t>(packet_code::incompatible));
        Writer unavailable_branch;
        unavailable_branch.header(static_cast<std::uint32_t>(packet_code::retry));
        QVERIFY(!response(q, {unavailable_branch.buffer()}));
        QCOMPARE(retries, 0);
        QVERIFY(!response(q, {unsupported.buffer()}));
        QCOMPARE(retries, 1);
        q.exclusions = {"F:/sample/private"};
        QVERIFY(!response(q, {block.buffer(), finish.buffer()}));
        q.exclusions.clear();
        q.depth = 1;
        QVERIFY(!response(q, {block.buffer(), finish.buffer()}));
    }

    void space_progress_reports_only_new_rows_before_journal_replacements() {
        using namespace volume_index;
        request q{"C:/study", purpose::space, -1, {}, 17, {}};
        QStringList observed;
        q.listed = [&](const directory &folder, qsizetype first) {
            for (auto i = first; i < folder.files.size(); ++i)
                observed.append(folder.files.at(i).name);
        };
        const auto first = directory_packet(q, u"", 1, 0, {{u"first", 2}});
        const auto next = directory_packet(q, u"", 1, 0, {{u"second", 3}});
        const auto replacement = directory_packet(q, u"", 1, 0, {{u"final", 4}});
        const auto result = response(q, {first, next, changed_parent(q, u"", true), replacement, complete_packet(q)});
        QCOMPARE(observed, QStringList({"first", "second"}));
        QVERIFY(result);
        QCOMPARE(result->directories.first().files.size(), 1);
        QCOMPARE(result->directories.first().files.first().name, QString("final"));
        observed.clear();
        auto broken = next;
        broken.pop_back();
        QVERIFY(!response(q, {first, broken}));
        QCOMPARE(observed, QStringList({"first"}));
        // A server can request an ordinary scan before starting a listing (for example no journal).
        int retries = 0;
        q.on_retry = [&] { ++retries; };
        Writer retry;
        retry.header(static_cast<std::uint32_t>(packet_code::retry));
        QVERIFY(!response(q, {first, retry.buffer()}));
        QCOMPARE(retries, 0);
        QVERIFY(!response(q, {retry.buffer()}));
        QCOMPARE(retries, 1);
        observed.clear();
        QVERIFY(!response(q, {directory_packet(q, u"orphan", 3, 99, {{u"private", 4}}), complete_packet(q)}));
        QVERIFY(observed.isEmpty());
        q.cancelled = [&] { return !observed.isEmpty(); };
        observed.clear();
        QVERIFY(!response(q, {first, next, complete_packet(q)}));
        QCOMPARE(observed, QStringList({"first"}));
    }

    void ntfs_completion_replaces_old_subtree_and_retains_all_links() {
        using namespace volume_index;
        const request q{"C:/study", purpose::space, -1, {}, 17, {}};
        auto gap = packet(q, packet_code::gap);
        gap.text(u"");
        const auto data =
            response(q, {directory_packet(q, u"", 1, 0, {{u"removed.txt", 5}}),
                         directory_packet(q, u"old", 2, 1, {{u"stale.txt", 6}}), changed_parent(q, u"", true),
                         directory_packet(q, u"", 1, 0, {{u"arrived.txt", 7}, {u"second.txt", 7}}),
                         directory_packet(q, u"moved", 2, 1), gap.buffer(), complete_packet(q)});
        QVERIFY(data);
        QCOMPARE(data->directories.size(), 2);
        QVERIFY(!data->directories.contains(normalized_path("C:/study/old")));
        const auto &root = data->directories.first();
        QCOMPARE(root.children, QStringList{"C:/study/moved"});
        QCOMPARE(root.skipped, 1u);
        QCOMPARE(root.files.size(), 2);
        QCOMPARE(root.files.at(0).name, QString("arrived.txt"));
        QCOMPARE(root.files.at(0).identity, root.files.at(1).identity);
        QCOMPARE(root.files.at(0).identity.size(), 24);
        QCOMPARE(root.files.at(0).links, 2);
        QCOMPARE(root.files.at(0).size, 120);
        QCOMPARE(root.files.at(0).allocated, 4096);
        QCOMPARE(root.files.at(0).modified, 3);
        QCOMPARE(root.files.at(0).created, 1);
        QCOMPARE(root.files.at(0).write_time, 116444736000030000LL);
        QCOMPARE(data->completion.access_ms, 20u);
        QCOMPARE(data->completion.refinement_ms, 30u);
    }

    void ntfs_stale_cancelled_and_partial_replies_never_advance_the_cursor() {
        using namespace volume_index;
        request q{"C:/study", purpose::names, 1, {"C:/study/private"}, 33, {}};
        q.binding = "profile-one";
        const auto listing = directory_packet(q, u"", 1, 0);
        const auto done = complete_packet(q);
        QVERIFY(!response(q, {listing}));
        QVERIFY(!response(q, {listing, directory_packet(q, u"private", 2, 1), done}));
        QVERIFY(!response(q, {listing, directory_packet(q, u"sub\\deep", 3, 2), done}));
        QVERIFY(!response(q, {listing, directory_packet(q, u"..\\outside", 4, 1), done}));
        QVERIFY(!response(q, {listing, directory_packet(q, u"orphan", 5, 4), done}));
        QVERIFY(!response(q, {listing, changed_parent(q, u"missing", true), done}));
        QVERIFY(!response(q, {listing, directory_packet(q, u"link", 6, 1, {{u"..", 7}}), done}));
        const auto initial = response(q, {listing, done});
        QVERIFY(initial);
        const auto position = initial->completion.cursor;
        QVERIFY(!position.isEmpty());
        q.generation++;
        QVERIFY(!response(q, {listing, done}));
        const auto changed = changed_parent(q, u"edited", false);
        const auto checkpoint = complete_packet(q);
        QVERIFY(!response(q, {changed}, position));
        const auto restarted = response(q, {changed, checkpoint}, position);
        QVERIFY(restarted);
        QCOMPARE(restarted->completion.folders, QStringList{"C:/study/edited"});
        q.binding = "profile-two";
        QVERIFY(!response(q, {changed, checkpoint}, position));
        q.binding = "profile-one";
        q.exclusions.clear();
        QVERIFY(!response(q, {changed, checkpoint}, position));
        q.exclusions.append("C:/study/private");
        q.cancelled = [] { return true; };
        QVERIFY(!response(q, {changed, checkpoint}, position));
    }

    void failed_change_restores_missing_and_existing_keys_and_can_retry() {
        static bool writable = true;
        static int attempts = 0;
        const auto format = QSettings::registerFormat(
            "fixture",
            [](QIODevice &device, QSettings::SettingsMap &data) {
                QDataStream stream(&device);
                stream >> data;
                return stream.status() == QDataStream::Ok;
            },
            [](QIODevice &device, const QSettings::SettingsMap &data) {
                ++attempts;
                if (!writable)
                    return false;
                QDataStream stream(&device);
                stream << data;
                return stream.status() == QDataStream::Ok;
            });
        QVERIFY(format != QSettings::InvalidFormat);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("profile.fixture");
        const auto confirmation = QStringLiteral("sources/confirm_removal");
        const auto startup = QStringLiteral("behavior/startup");
        {
            QSettings settings(path, format);
            QVERIFY(profile_settings::apply_changes(settings, {{startup, "show"}}));
            writable = false;
            attempts = 0;
            QVERIFY(!profile_settings::apply_changes(settings, {{startup, "tray"}, {confirmation, false}}));
            QVERIFY(attempts >= 2);
            QVERIFY(!settings.contains(confirmation));
            QVERIFY(settings.value(confirmation, true).toBool());
            QCOMPARE(settings.value(startup).toString(), QString("show"));
            writable = true;
            QVERIFY(profile_settings::apply_changes(settings, {{startup, "tray"}}));
        }
        QSettings reopened(path, format);
        QCOMPARE(reopened.value(startup).toString(), QString("tray"));
        QVERIFY(!reopened.contains(confirmation));
        QVERIFY(reopened.value(confirmation, true).toBool());
    }

    void typed_values_data() {
        QTest::addColumn<QVariant>("value");
        QTest::newRow("window-geometry") << QVariant(QByteArray("abc\0xyz", 7));
        QTest::newRow("signed-limit") << QVariant::fromValue(std::numeric_limits<qint64>::min());
        QTest::newRow("unsigned-limit") << QVariant::fromValue(std::numeric_limits<quint64>::max());
        QTest::newRow("window-position") << QVariant(QRect(-1900, 20, 1120, 700));
        QTest::newRow("shortcut") << QVariant::fromValue(QKeySequence("Ctrl+Alt+Space", QKeySequence::PortableText));
        QTest::newRow("empty-path-list") << QVariant(QStringList{});
        QTest::newRow("file-metadata") << QVariant(
            QVariantMap{{"report.pdf", QVariantMap{{"tags", QStringList{"work", "draft"}}, {"favorite", true}}}});
    }

    void typed_values() {
        QFETCH(QVariant, value);
        const auto decoded = profile_settings::decode(profile_settings::encode(value));
        QCOMPARE(decoded.metaType().id(), value.metaType().id());
        QCOMPARE(decoded, value);
    }

    void malformed_setting_data() {
        QTest::addColumn<QByteArray>("encoded");
        QTest::newRow("unknown-type") << QByteArray(R"({"type":"unknown","value":"text"})");
        QTest::newRow("invalid-binary") << QByteArray(R"({"type":"QByteArray","value":"**"})");
        QTest::newRow("out-of-range-int") << QByteArray(R"({"type":"int","value":"2147483648"})");
        QTest::newRow("negative-unsigned") << QByteArray(R"({"type":"uint","value":"-1"})");
        QTest::newRow("list-element-type") << QByteArray(R"({"type":"QStringList","value":["work",42]})");
        QTest::newRow("incomplete-map-entry") << QByteArray(R"({"type":"QVariantMap","value":{"x":{}}})");
    }

    void malformed_setting() {
        QFETCH(QByteArray, encoded);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, profile_settings::decode(encoded));
    }

    void transfer_rejects_local_capabilities() {
        for (const auto *key :
             {"ai/enabled", "AI/openai/credential", "automation/login", "Automation/approval", "content/enabled",
              "Content/roots", "Archive/reference", "observations/enabled", "organizer/years/key", "storage/volumes",
              "discovery/folders", "Discovery/deferred", "service/offers", "Service/disabled"}) {
            const profile_settings::values injected{{key, true}};
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, profile_settings::validate_keys(injected));
        }
    }

    void restore_keeps_local_token_state_data() {
        QTest::addColumn<bool>("local_marker");
        QTest::newRow("destination-with-token") << true;
        QTest::newRow("destination-without-token") << false;
    }

    void restore_keeps_local_token_state() {
        QFETCH(bool, local_marker);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto db_path = directory.filePath("profile.db");
        const auto ini_path = directory.filePath("profile.ini");
        const auto backup_path = directory.filePath("transfer.foradeckprofile");
        { Database empty_profile(db_path); }
        QCoreApplication::setApplicationVersion("1.0.0");
        const QByteArray geometry("window\0position", 15);
        {
            QSettings source(ini_path, QSettings::IniFormat);
            source.setValue("window/geometry", geometry);
            source.setValue("ai/enabled", true);
            source.setValue("ai/permissions", QStringList{"apps.edit"});
            source.setValue("automation/login", "42");
            source.setValue("files/mode", "basic");
            source.setValue("files/roots", QStringList{directory.path()});
            source.setValue("content/enabled", true);
            source.setValue("content/roots", QStringList{directory.path()});
            source.setValue(profile_settings::token_marker, !local_marker);
            source.sync();
            QCOMPARE(source.status(), QSettings::NoError);
        }
        ProfileBackup::create(backup_path, db_path, ini_path);
        const auto preview = ProfileBackup::inspect(backup_path);
        QCOMPARE(preview.counts.value("settings"), 3);
        {
            QSettings destination(ini_path, QSettings::IniFormat);
            destination.clear();
            destination.setValue("local/only", "previous value");
            destination.setValue("content/roots", QStringList{"previous"});
            destination.setValue(profile_settings::token_marker, local_marker);
            destination.sync();
            QCOMPARE(destination.status(), QSettings::NoError);
        }
        const QDir recovery(ProfileBackup::restore(backup_path, db_path, ini_path, preview.fingerprint));
        QSettings restored(ini_path, QSettings::IniFormat);
        QCOMPARE(restored.value("window/geometry").toByteArray(), geometry);
        QVERIFY(!restored.contains("ai/enabled"));
        QVERIFY(!restored.contains("ai/permissions"));
        QVERIFY(!restored.contains("automation/login"));
        QCOMPARE(restored.value("files/mode").toString(), "off");
        QCOMPARE(restored.value("files/roots").toStringList(), QStringList{directory.path()});
        QVERIFY(!restored.contains("content/enabled"));
        QVERIFY(!restored.contains("content/roots"));
        QCOMPARE(restored.value(profile_settings::token_marker).toBool(), local_marker);
        QVERIFY(!restored.contains("local/only"));
        QSettings previous(recovery.filePath("settings.ini"), QSettings::IniFormat);
        QCOMPARE(previous.value("local/only").toString(), QString("previous value"));
        QCOMPARE(ProfileBackup::inspect(recovery.filePath("previous.foradeckprofile")).counts.value("settings"), 1);
    }
};

QTEST_GUILESS_MAIN(ProfileSettingsTest)
#include "profile_settings_test.moc"

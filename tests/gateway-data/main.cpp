#include "gateway_data.hpp"
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {
using namespace loom_ai;
constexpr auto prefix = L"org.loom.ai.llm/vllm/";
const auto first = std::wstring(prefix) + std::wstring(64, L'a');
const auto second = std::wstring(prefix) + std::wstring(64, L'7');

void check(bool value, const char* message)
{
    if (!value) throw std::runtime_error(message);
}

// The enumerated blobs must be copies. Wiping a copy must not erase a
// surviving entry in the store, including a failed or out-of-scope deletion.
struct Entry {
    std::wstring target;
    DWORD type = CRED_TYPE_GENERIC;
    bool present = true;
};
struct Copy {
    CREDENTIALW record{};
    std::array<BYTE, 4> bytes{1, 2, 3, 4};
};
struct MemoryStore {
    std::vector<Entry> entries;
    std::vector<Copy> copies;
    std::vector<PCREDENTIALW> records;
    std::vector<std::wstring> attempts;
    std::wstring denied, vanished;
    bool denyEnumeration = false;
    int enumerations = 0, releases = 0;
};
MemoryStore store;

BOOL WINAPI enumerate(LPCWSTR filter, DWORD flags, DWORD* count, PCREDENTIALW** result)
{
    check(filter && std::wstring(filter) == std::wstring(prefix) + L"*" && flags == 0,
          "Unexpected credential filter");
    check(store.records.empty(), "Earlier enumeration was not released");
    ++store.enumerations;
    if (store.denyEnumeration) {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    store.copies.reserve(store.entries.size());
    for (auto& item : store.entries) {
        if (!item.present) continue;
        // Also return decoys outside the prefix to test the independent ownership check.
        auto& copy = store.copies.emplace_back();
        copy.record.Type = item.type;
        copy.record.TargetName = item.target.data();
        copy.record.CredentialBlob = copy.bytes.data();
        copy.record.CredentialBlobSize = DWORD(copy.bytes.size());
        store.records.push_back(&copy.record);
    }
    if (store.records.empty()) {
        SetLastError(ERROR_NOT_FOUND);
        return FALSE;
    }
    *count = DWORD(store.records.size());
    *result = store.records.data();
    return TRUE;
}

BOOL WINAPI erase(LPCWSTR target, DWORD type, DWORD flags)
{
    check(target && type == CRED_TYPE_GENERIC && !flags, "Invalid deletion arguments");
    store.attempts.emplace_back(target);
    for (auto& item : store.entries) {
        if (item.type != type || item.target != target || !item.present) continue;
        if (item.target == store.denied) {
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        item.present = false;
        if (item.target == store.vanished) {
            SetLastError(ERROR_NOT_FOUND);
            return FALSE;
        }
        return TRUE;
    }
    throw std::runtime_error("Unknown or already deleted target");
}

void WINAPI release(PVOID records)
{
    check(!store.records.empty() && records == store.records.data(), "Wrong buffer released");
    for (const auto& copy : store.copies)
        check(std::all_of(copy.bytes.begin(), copy.bytes.end(), [](BYTE b) { return b == 0; }),
              "Enumeration blob was not wiped");
    ++store.releases;
    store.records.clear();
    store.copies.clear();
}

static_assert(std::is_same_v<decltype(&enumerate), decltype(&::CredEnumerateW)>);
static_assert(std::is_same_v<decltype(&erase), decltype(&::CredDeleteW)>);
static_assert(std::is_same_v<decltype(&release), decltype(&::CredFree)>);

void seed(const QString& name)
{
    QFile file(name);
    check(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write("fixture") == 7,
          "Cannot create isolated fixture");
}

void verify()
{
    QDir base(QStringLiteral(LOOM_TEST_ROOT));
    check(base.isAbsolute(), "Build directory is not absolute");
    for (QDir part = base;;) {
        const auto path = QDir::toNativeSeparators(part.absolutePath()).toStdWString();
        const auto attributes = GetFileAttributesW(path.c_str());
        check(attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT),
              "Missing or redirected build directory");
        if (part.isRoot()) break;
        check(part.cdUp(), "Cannot validate build directory");
    }
    QTemporaryDir isolated(base.filePath("uninstall-XXXXXX"));
    check(isolated.isValid() && QFileInfo(isolated.path()).absolutePath() == base.absolutePath(),
          "Cannot allocate isolated test directory");
    const auto model = isolated.filePath("loom-ai-model.json");
    const auto other = isolated.filePath("loom-ai-session.json");
    seed(other);
    auto run = [&](bool success, bool keepFile) {
        const auto result = gateway_data::removeGatewayData<enumerate, erase, release>(isolated.path());
        check(success ? result.hasValue() : !result.hasValue() &&
              result.error().code == plugin_runtime::ErrorCode::CleanupFailed, "Unexpected cleanup status");
        check(QFileInfo::exists(model) == keepFile && QFileInfo::exists(other), "Unexpected profile file change");
    };
    seed(model);
    store.entries = {{first}, {second}, {first, CRED_TYPE_DOMAIN_PASSWORD},
                     {std::wstring(prefix) + std::wstring(64, L'A')},
                     {first.substr(0, first.size() - 1)}, {first + L"0"}, {first + L"\n"},
                     {std::wstring(prefix) + std::wstring(64, L'g')}, {L"other/" + first}};
    run(true, false);
    check(store.attempts == std::vector<std::wstring>{first, second} && store.releases == 1
          && std::all_of(store.entries.begin() + 2, store.entries.end(), [](const Entry& e) { return e.present; }),
          "Deletion escaped the exact owned target set");
    run(true, false);
    check(store.attempts.size() == 2 && store.releases == 2, "Second cleanup changed retained entries");
    std::cout << "PASS exact owner/type, unrelated files, blob wipe, idempotent repeat\n";

    store = {};
    seed(model);
    store.denyEnumeration = true;
    run(false, true);
    check(store.attempts.empty() && !store.releases, "Enumeration failure touched records");
    store.denyEnumeration = false;
    run(true, false);
    check(store.enumerations == 2 && !store.releases, "Empty enumeration not accepted");
    std::cout << "PASS enumeration denial preserves settings, empty store retry\n";

    store = {};
    seed(model);
    store.entries = {{first}, {second}};
    store.denied = first;
    run(false, true);
    check(store.entries[0].present && !store.entries[1].present && store.releases == 1,
          "Partial deletion did not retain the failed record or wipe the copies");
    store.denied.clear();
    run(true, false);
    check(store.attempts == std::vector<std::wstring>{first, second, first} && store.releases == 2,
          "Retry did not remove exactly the remaining item");
    std::cout << "PASS partial deletion and successful retry\n";

    store = {};
    seed(model);
    store.entries = {{first}};
    store.vanished = first;
    run(true, false);
    check(store.releases == 1 && store.attempts.size() == 1, "Concurrent removal not handled");
    std::cout << "PASS already removed credential\n";

    store = {};
    check(QDir(isolated.path()).mkdir("loom-ai-model.json"), "Cannot create deletion blocker");
    seed(QDir(model).filePath("keep.txt"));
    run(false, true);
    check(QFileInfo::exists(QDir(model).filePath("keep.txt")), "Directory contents removed");
    check(isolated.remove(), "Test fixture was not cleared");
    std::cout << "PASS settings removal error, isolated fixture cleaned\n";
}
}

int main()
{
    try { verify(); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

#pragma once
#include <plugin_runtime/result.hpp>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <windows.h>
#include <wincred.h>

namespace loom_ai::gateway_data {
namespace pr = plugin_runtime;
inline constexpr auto settingsName = "loom-ai-model.json";

// No default backend. Only the production gateway binds these to WinCred.
template<auto Enumerate, auto Erase, auto Release>
pr::Result<void> removeGatewayData(const QString& directory)
{
    using Result = pr::Result<void>;
    DWORD count = 0;
    PCREDENTIALW* records = nullptr;
    if (Enumerate(L"org.loom.ai.llm/vllm/*", 0, &count, &records)) {
        const QRegularExpression owned(QStringLiteral("\\Aorg\\.loom\\.ai\\.llm/vllm/[0-9a-f]{64}\\z"));
        bool failed = false;
        for (DWORD i = 0; i < count; ++i) {
            auto record = records[i];
            if (record->Type == CRED_TYPE_GENERIC && owned.match(QString::fromWCharArray(record->TargetName)).hasMatch()
                && !Erase(record->TargetName, CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND) failed = true;
            if (record->CredentialBlobSize) SecureZeroMemory(record->CredentialBlob, record->CredentialBlobSize);
        }
        Release(records);
        if (failed) return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed,"Cannot remove gateway credentials"));
    } else if (GetLastError() != ERROR_NOT_FOUND)
        return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed,"Cannot enumerate gateway credentials"));
    QFile file(QDir(directory).filePath(settingsName));
    if (file.exists() && !file.remove())
        return Result::failure(pr::makeError(pr::ErrorCode::CleanupFailed, file.errorString().toStdString()));
    return Result::success();
}
}

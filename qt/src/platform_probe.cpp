#include "platform_probe.h"
#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#else
#include <QFile>
#include <cerrno>
#include <cstdio>
#include <cstring>
#endif

QStringList nativeFolderFlags(const QString &nativePath) {
    QStringList flags;
#ifdef Q_OS_WIN
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<const wchar_t *>(nativePath.utf16()));
    if (attributes == INVALID_FILE_ATTRIBUTES) return flags;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) flags << "reparse point (cloud placeholder or junction)";
    if (attributes & 0x400000) flags << "recall on data access (OneDrive Files On-Demand)";  // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    if (attributes & FILE_ATTRIBUTE_READONLY) flags << "read-only";
    if (attributes & FILE_ATTRIBUTE_ENCRYPTED) flags << "EFS-encrypted";
#else
    Q_UNUSED(nativePath);
#endif
    return flags;
}

QString renameOverNative(const QString &from, const QString &to) {
#ifdef Q_OS_WIN
    if (MoveFileExW(reinterpret_cast<const wchar_t *>(from.utf16()), reinterpret_cast<const wchar_t *>(to.utf16()), MOVEFILE_REPLACE_EXISTING))
        return {};
    const DWORD code = GetLastError();
    wchar_t *text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                   reinterpret_cast<wchar_t *>(&text), 0, nullptr);
    const QString message = text ? QString::fromWCharArray(text).trimmed() : QString();
    if (text) LocalFree(text);
    return QString("%1 (error %2)").arg(message.isEmpty() ? QString("refused") : message).arg(code);
#else
    if (std::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0) return {};
    return QString::fromLocal8Bit(strerror(errno));
#endif
}

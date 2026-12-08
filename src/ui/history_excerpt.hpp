#pragma once

#include <QString>

namespace loom::ai::ui {

/** QString offsets in the public answer displayed by the plain-text selection dialog. */
struct HistoryExcerpt {
    QString runId;
    int start = 0;
    int length = 0;

    static QString displayText(QString answer)
    {
        return answer.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
                     .replace(QLatin1Char('\r'), QLatin1Char('\n'))
                     .replace(QChar::LineSeparator, QLatin1Char('\n'))
                     .replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    }

    QString textFrom(const QString& publicAnswer) const
    {
        if (runId.isEmpty() || start < 0 || length <= 0) return {};
        const auto answer = displayText(publicAnswer);
        if (start > answer.size() - length) return {};
        if (answer.at(start).isLowSurrogate() || answer.at(start + length - 1).isHighSurrogate()) return {};
        return answer.mid(start, length);
    }

    QString materialName() const
    {
        return QStringLiteral("公开回答 %1 [%2, %3)").arg(runId).arg(start).arg(qint64(start) + length);
    }
};

} // namespace loom::ai::ui

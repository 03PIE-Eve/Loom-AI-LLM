/** @file p2_cases.hpp
 * @brief 契约 9 安装验收入口。
 */
#pragma once
#include <QDir>

class InstalledHost;

/** @brief 单装 Materials，在同一宿主中核对工具代次、摘要和取消。 */
void exerciseMaterialGeneration(InstalledHost& host, const QDir& packages);

/** @brief 从相同打包方式的对照组和负例中核对安装审阅的拒绝边界。 */
void exerciseInvalidPackages(InstalledHost& host, const QDir& packages);

/** @brief 通过真实安装审阅决定是否安装可选压缩，核对三项必需服务。 */
void installChat(InstalledHost& host, const QDir& packages, bool minimal);

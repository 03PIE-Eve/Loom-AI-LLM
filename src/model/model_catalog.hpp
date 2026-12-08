#pragma once

#include "model_gateway.hpp"

namespace loom_ai {

struct ModelCatalogResult {
    ModelStatus status;
    QString error;
    QStringList models;
};

QUrl modelCatalogEndpoint(const QUrl& chatEndpoint);
/** nullopt reads the saved credential for this exact chat endpoint. An empty override omits authorization. */
ModelCatalogResult discoverLocalModels(const QUrl& chatEndpoint, const std::optional<QByteArray>& keyOverride,
                                       const Cancelled& cancelled);
}

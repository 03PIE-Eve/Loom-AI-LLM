#include "installed_images.hpp"
#include "installed_chat.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QTreeWidget>

namespace {
const QString sourceName = QStringLiteral("private-swatch-source.png");
const QString firstPrompt = QStringLiteral("What color is the left half of the image? Reply with one English color word.");
const QString followupPrompt = QStringLiteral("Repeat the color you just answered, using the same one word.");
const QString imageAnswer = QStringLiteral("The fixture saw red and blue pixels.");
const QString textAnswer = QStringLiteral("The text-only follow-up arrived.");

void chooseImage(const InstalledHost& host, const QString& path)
{
    auto* add = control<QPushButton>(host, "loomAiAddImage");
    verify(add->isVisible() && add->isEnabled(), "an enabled image model should expose the image picker");
    add->click();
    auto* picker = control<QFileDialog>(host, "loomAiImagePicker");
    verify(QMetaObject::invokeMethod(picker, "fileSelected", Qt::DirectConnection, Q_ARG(QString, path)),
        "could not select the synthetic image in the installed picker");
    picker->reject();
}

void replace(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    verify(file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit(),
        "could not replace the synthetic image at its original path");
}

void expectImageHistory(const InstalledHost& host, bool includesFollowup)
{
    const bool live = !qEnvironmentVariableIsEmpty("LOOM_AI_TEST_IMAGE_ENDPOINT");
    until([&] {
        const auto labels = host.chat()->findChildren<QLabel*>("loomAiHistoryImage");
        const bool answersComplete = live ? answersWith(host, QStringLiteral("red"), Qt::CaseInsensitive) == (includesFollowup ? 2 : 1)
                                         : answersWith(host, imageAnswer) == 1 && (!includesFollowup || answersWith(host, textAnswer) == 1);
        return labels.size() == 1 && labels.first()->text().contains(sourceName) && answersComplete &&
               control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "installed history did not restore the image label and its answers", live ? 80000 : 15000);
}

void expectLocalPreview(const InstalledHost& host, const QString& screenshot)
{
    auto* open = control<QPushButton>(host, "loomAiOpenHistoryImage");
    until([&] { return open->isVisible() && open->isEnabled(); },
        "the admitted image should have a preview action");
    open->click();
    auto* dialog = control<QDialog>(host, "loomAiHistoryImagePreview");
    auto* pixels = dialog->findChild<QLabel*>("loomAiHistoryImagePixels");
    verify(pixels != nullptr, "the preview did not create the image view");
    until([&] { return dialog->isVisible() && !pixels->pixmap(Qt::ReturnByValue).isNull(); },
        "the preview did not decode stored pixels");
    const auto frame = pixels->pixmap(Qt::ReturnByValue).toImage();
    verify(frame.pixelColor(frame.width() / 4, frame.height() / 2) == QColor(224, 33, 42)
            && frame.pixelColor(frame.width() * 3 / 4, frame.height() / 2) == QColor(26, 78, 223),
        "the preview did not use the original admitted pixels");
    verify(dialog->grab().save(screenshot), "could not capture the local image preview");
    dialog->reject();
}
}

void exerciseInstalledImages(InstalledHost& host, const QString& trial, const QString& evidence, bool reopen)
{
    const QDir root(trial);
    const QDir captures(evidence);
    const auto sourcePath = root.filePath(sourceName);
    auto* addImage = control<QPushButton>(host, "loomAiAddImage");
    const auto model = qEnvironmentVariable("LOOM_AI_VLLM_MODEL");
    until([&] { return !model.isEmpty() && control<QPushButton>(host, "loomAiModel")->text().contains(model); },
        "installed image trial did not open its isolated model configuration");
    if (reopen) {
        verify(!QFile::exists(sourcePath) && addImage->isVisible(), "cold start did not retain the model's image setting");
        expectImageHistory(host, true);
        expectLocalPreview(host, captures.filePath(QStringLiteral("image-preview-reopened.png")));
        host.capture(captures.filePath(QStringLiteral("image-reopened.png")));
        return;
    }

    verify(!addImage->isVisible(), "the configured model should not inherit image input from a different route");
    control<QPushButton>(host, "loomAiModel")->click();
    auto* settings = control<QDialog>(host, "loomAiModelSettings");
    auto* capability = settings->findChild<QCheckBox*>("loomAiEnableImageInput");
    auto* actions = settings->findChild<QDialogButtonBox*>("loomAiModelActions");
    verify(capability && capability->isEnabled() && !capability->isChecked() && actions,
        "the loopback model should be explicitly opted into image input");
    capability->click();
    actions->button(QDialogButtonBox::Save)->click();
    until([&] { return addImage->isVisible() && addImage->isEnabled(); }, "configured image input did not appear");

    QFile original(sourcePath);
    QFile replacement(root.filePath(QStringLiteral("replacement.png")));
    verify(original.open(QIODevice::ReadOnly) && replacement.open(QIODevice::ReadOnly), "missing image wire fixtures");
    const auto originalBytes = original.readAll();
    const auto replacementBytes = replacement.readAll();
    original.close();
    replacement.close();
    verify(!originalBytes.isEmpty() && !replacementBytes.isEmpty() && originalBytes != replacementBytes,
        "image replacement fixture must have different pixels");
    chooseImage(host, sourcePath);
    auto* prompt = control<QPlainTextEdit>(host, "loomAiPrompt");
    auto* send = control<QPushButton>(host, "loomAiSend");
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    prompt->setPlainText(firstPrompt);
    verify(consent->isVisible() && !consent->isChecked() && !send->isEnabled(),
        "image attachment must remain unsent before the current turn is approved");
    replace(sourcePath, replacementBytes);
    consent->click();
    verify(send->isEnabled(), "approved image prompt should permit a send attempt");
    send->click();
    until([&] { return control<QLabel>(host, "loomAiStatus")->text().contains("The selected image changed"); },
        "changed image did not require replacement selection");

    replace(sourcePath, originalBytes);
    chooseImage(host, sourcePath);
    verify(!consent->isChecked() && !send->isEnabled(), "selecting a replacement kept the previous image approval");
    consent->click();
    verify(send->isEnabled(), "the reselected and approved source was not ready to send");
    send->click();
    expectImageHistory(host, false);
    host.capture(captures.filePath(QStringLiteral("image-answer.png")));
    verify(QFile::remove(sourcePath), "could not remove the approved source after its Run completed");
    expectLocalPreview(host, captures.filePath(QStringLiteral("image-preview.png")));

    submit(host, followupPrompt);
    auto* history = control<QDialog>(host, "loomAiHistoryConsent");
    auto* include = history->findChild<QPushButton*>("loomAiIncludeHistory");
    verify(history->isVisible() && include, "an image turn should require review of the next turn's text history");
    include->click();
    expectImageHistory(host, true);
}

namespace {
const QString ownerImage = QStringLiteral("Snapshot Cedar. What color is the left half? Reply with one English color word.");
const QString otherImage = QStringLiteral("Snapshot Juniper. What color is the left half? Reply with one English color word.");
const QString reusedImage = QStringLiteral("Reuse Cedar. What color is the left half? Reply with one English color word.");
const auto ownerTitle = QStringLiteral("Snapshot Cedar");
const auto otherTitle = QStringLiteral("Snapshot Juniper");

bool liveReuse() { return !qEnvironmentVariableIsEmpty("LOOM_AI_TEST_HISTORY_IMAGE_REUSE_ENDPOINT"); }

void awaitReuseAnswer(InstalledHost& host, const QString& answer, int expectedImages, int expectedAnswers = 1)
{
    until([&] {
        return answersWith(host, answer, Qt::CaseInsensitive) == expectedAnswers &&
               host.chat()->findChildren<QLabel*>(QStringLiteral("loomAiHistoryImage")).size() == expectedImages &&
               control<QPushButton>(host, "loomAiStop")->isHidden();
    }, "the approved historical image turn did not finish", liveReuse() ? 75000 : 12000);
}

void configureImageRoute(InstalledHost& host, const QString& endpoint, bool measure)
{
    verify(!endpoint.isEmpty(), "missing isolated history-image endpoint");
    control<QPushButton>(host, "loomAiModel")->click();
    auto* dialog = control<QDialog>(host, "loomAiModelSettings");
    auto* address = dialog->findChild<QLineEdit*>("loomAiEndpoint");
    auto* image = dialog->findChild<QCheckBox*>("loomAiEnableImageInput");
    auto* budget = dialog->findChild<QCheckBox*>("loomAiAutoCompactContext");
    auto* actions = dialog->findChild<QDialogButtonBox*>("loomAiModelActions");
    verify(address && image && budget && actions, "model settings did not expose the test route controls");
    address->setText(endpoint);
    verify(image->isEnabled() && (!measure || budget->isEnabled()), "the controlled route did not offer image input and tokenization");
    image->setChecked(true);
    budget->setChecked(measure);
    actions->button(QDialogButtonBox::Save)->click();
    until([&] { return control<QPushButton>(host, "loomAiAddImage")->isVisible(); }, "the controlled image route did not appear");
}

void allowWire(const QDir& trial, const QString& name)
{
    QFile marker(trial.filePath(name));
    verify(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly), "could not mark the scripted image send boundary");
    marker.close();
}

void seedImageTurn(InstalledHost& host, const QDir& trial, const QString& text, bool owner)
{
    until([&] {
        const auto* button = control<QPushButton>(host, "loomAiAddImage");
        return button->isVisible() && button->isEnabled();
    }, "the image picker did not become ready for the selected session");
    chooseImage(host, trial.filePath(sourceName));
    control<QPlainTextEdit>(host, "loomAiPrompt")->setPlainText(text);
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    auto* send = control<QPushButton>(host, "loomAiSend");
    verify(consent->isVisible() && !consent->isChecked() && !send->isEnabled(), "an image was already authorized on selection");
    consent->click();
    verify(send->isEnabled(), "approved seed image could not be sent");
    allowWire(trial, owner ? QStringLiteral("allow-owner-image") : QStringLiteral("allow-other-image"));
    send->click();
    awaitReuseAnswer(host, liveReuse() ? (owner ? QStringLiteral("red") : QStringLiteral("blue")) :
                     (owner ? QStringLiteral("Cedar accepted pixels") : QStringLiteral("Juniper accepted pixels")), 1);
}

void initializeReuse(InstalledHost& host, const QDir& trial)
{
    configureImageRoute(host, qEnvironmentVariable("LOOM_AI_VLLM_ENDPOINT"), false);
    seedImageTurn(host, trial, ownerImage, true);
    control<QPushButton>(host, "loomAiNew")->click();
    until([&] { return host.chat()->findChildren<QLabel*>(QStringLiteral("loomAiHistoryImage")).isEmpty(); },
          "new session still exposed the old attachment");
    QFile next(trial.filePath(QStringLiteral("same-name-replacement.png")));
    verify(next.open(QIODevice::ReadOnly), "missing opposite-color source fixture");
    replace(trial.filePath(sourceName), next.readAll());
    seedImageTurn(host, trial, otherImage, false);
    verify(QFile::remove(trial.filePath(sourceName)), "could not remove the local source after both submissions");
}

QPushButton* openForQuestion(InstalledHost& host, const QString& prompt)
{
    for (auto* bubble : host.chat()->findChildren<QFrame*>(QStringLiteral("loomAiUserBubble"))) {
        for (const auto* label : bubble->findChildren<QLabel*>())
            if (label->text() == prompt)
                return bubble->findChild<QPushButton*>(QStringLiteral("loomAiOpenHistoryImage"));
    }
    return nullptr;
}

void selectOwner(InstalledHost& host, bool owner)
{
    const auto title = owner ? ownerTitle : otherTitle;
    const auto prompt = owner ? ownerImage : otherImage;
    auto* sessions = control<QTreeWidget>(host, "loomAiSessions");
    QList<QTreeWidgetItem*> matches;
    until([&] {
        matches = sessions->findItems(title, Qt::MatchStartsWith | Qt::MatchRecursive);
        return matches.size() == 1;
    }, "the requested image owner did not appear in the cold catalog");
    sessions->setCurrentItem(matches.first());
    until([&] {
        const auto* preview = openForQuestion(host, prompt);
        return preview && preview->isEnabled();
    }, "the image owner did not show its history entry");
}

QDialog* previewReuse(InstalledHost& host, const QString& prompt, bool redOnLeft)
{
    auto* open = openForQuestion(host, prompt);
    verify(open && open->isEnabled(), "the requested historical attachment has no preview");
    open->click();
    auto* dialog = control<QDialog>(host, "loomAiHistoryImagePreview");
    auto* pixels = dialog->findChild<QLabel*>("loomAiHistoryImagePixels");
    verify(pixels, "historical preview did not have a pixel area");
    until([&] { return dialog->isVisible() && !pixels->pixmap(Qt::ReturnByValue).isNull(); }, "the stored image could not be previewed");
    const auto image = pixels->pixmap(Qt::ReturnByValue).toImage();
    verify(image.pixelColor(image.width() / 4, image.height() / 2) == (redOnLeft ? QColor(224, 33, 42) : QColor(26, 78, 223)),
           "the same-name preview used pixels belonging to the other image");
    return dialog;
}

void chooseReuse(InstalledHost& host, QDialog* dialog)
{
    auto* use = dialog->findChild<QPushButton*>("loomAiUseHistoryImage");
    verify(use, "historical preview did not offer reuse");
    until([&] { return use->isVisible() && use->isEnabled(); }, "historical preview reuse was not ready");
    QPointer<QDialog> preview(dialog);
    use->click();
    until([&] {
        const auto* draft = control<QLabel>(host, "loomAiMaterial");
        return (!preview || !preview->isVisible()) && draft->isVisible() && draft->text().contains(sourceName);
    }, "the exact historical image was not inserted in the current draft");
    const auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    verify(consent->isVisible() && !consent->isChecked() && !control<QPushButton>(host, "loomAiSend")->isEnabled(),
           "historical image reused permission from another Run or route");
}

QDialog* sendWithoutAutoConsent(InstalledHost& host)
{
    auto* send = control<QPushButton>(host, "loomAiSend");
    verify(send->isEnabled(), "approved historical image could not attempt a send");
    send->click();
    auto* dialog = control<QDialog>(host, "loomAiHistoryConsent");
    verify(dialog->isVisible(), "historical image did not ask separately about prior text");
    return dialog;
}

void sendReusedImage(InstalledHost& host, const QDir& trial, const QDir& evidence)
{
    verify(!QFile::exists(trial.filePath(sourceName)), "local source file was still available during historical reuse");
    selectOwner(host, true);
    auto* text = control<QPlainTextEdit>(host, "loomAiPrompt");
    auto* draft = control<QLabel>(host, "loomAiMaterial");
    auto* consent = control<QCheckBox>(host, "loomAiAllowMaterialUpload");
    auto* send = control<QPushButton>(host, "loomAiSend");
    text->setPlainText(reusedImage);
    chooseReuse(host, previewReuse(host, ownerImage, true));
    send->click();
    verify(text->toPlainText() == reusedImage && control<QPushButton>(host, "loomAiStop")->isHidden(),
           "an unapproved reuse changed the draft or started a Run");
    consent->click();
    sendWithoutAutoConsent(host)->reject();
    verify(text->toPlainText() == reusedImage && draft->isVisible(), "cancelling history confirmation lost the reusable draft");

    selectOwner(host, false);
    verify(!draft->isVisible(), "the other conversation inherited the owner's historical image draft");
    chooseReuse(host, previewReuse(host, otherImage, false));
    verify(!send->isEnabled(), "same-name image obtained another conversation's approval");

    selectOwner(host, true);
    text->setPlainText(reusedImage);
    chooseReuse(host, previewReuse(host, ownerImage, true));
    consent->click();
    configureImageRoute(host, qEnvironmentVariable("LOOM_AI_IMAGE_REUSE_NEW_ENDPOINT"), true);
    verify(!consent->isChecked(), "switching endpoints kept the old route's permission");
    if (!draft->isVisible()) chooseReuse(host, previewReuse(host, ownerImage, true));
    verify(text->toPlainText() == reusedImage && !send->isEnabled(), "the new route did not require image reapproval");
    host.capture(evidence.filePath(QStringLiteral("history-image-reuse-draft.png")));
    consent->click();
    auto* history = sendWithoutAutoConsent(host);
    auto* omit = history->findChild<QPushButton*>("loomAiOmitHistory");
    verify(omit && omit->isEnabled(), "the user could not limit output to the current input");
    allowWire(trial, QStringLiteral("allow-reused-image"));
    omit->click();
    awaitReuseAnswer(host, liveReuse() ? QStringLiteral("red") : QStringLiteral("Reused Cedar accepted pixels"), 2, liveReuse() ? 2 : 1);
    verify(!draft->isVisible() && !consent->isVisible() && text->toPlainText().isEmpty(),
           "successful admission did not consume the one-turn historical attachment");
}
}

void exerciseInstalledHistoryImageReuse(InstalledHost& host, const QString& root, const QString& evidence, const QString& phase)
{
    const QDir trial(root);
    until([&] { return control<QPlainTextEdit>(host, "loomAiPrompt")->isEnabled(); }, "image reuse history did not open");
    if (phase == QStringLiteral("image-reuse-init")) return initializeReuse(host, trial);
    if (phase == QStringLiteral("image-reuse-send")) return sendReusedImage(host, trial, QDir(evidence));
    if (phase == QStringLiteral("image-reuse-archived")) {
        control<QCheckBox>(host, "loomAiCatalogArchived")->setChecked(true);
        selectOwner(host, true);
        auto* preview = previewReuse(host, ownerImage, true);
        const auto* use = preview->findChild<QPushButton*>("loomAiUseHistoryImage");
        verify(use && !use->isEnabled(), "archived historical image offered a new send");
        preview->reject();
        return;
    }
    selectOwner(host, true);
    if (phase == QStringLiteral("image-reuse-reopen")) {
        verify(!QFile::exists(trial.filePath(sourceName)), "reopened historical image unexpectedly had a source file");
        previewReuse(host, ownerImage, true)->reject();
        auto* saved = previewReuse(host, reusedImage, true);
        verify(saved->grab().save(QDir(evidence).filePath(QStringLiteral("history-image-reuse-reopened.png"))),
               "could not capture the reused historical image after reopen");
        saved->reject();
        return;
    }

    verify(phase == QStringLiteral("image-reuse-tamper"), "unexpected image-reuse phase");
    openForQuestion(host, ownerImage)->click();
    auto* dialog = control<QDialog>(host, "loomAiHistoryImagePreview");
    auto* status = dialog->findChild<QLabel*>("loomAiHistoryImagePreviewStatus");
    auto* pixels = dialog->findChild<QLabel*>("loomAiHistoryImagePixels");
    auto* reuse = dialog->findChild<QPushButton*>("loomAiUseHistoryImage");
    verify(status && pixels && reuse, "invalid image preview did not expose its guard state");
    until([&] { return status->isVisible() && !status->text().contains(QStringLiteral("正在读取")); },
          "historical digest mismatch did not finish validation");
    verify(pixels->pixmap(Qt::ReturnByValue).isNull() && !reuse->isEnabled() &&
           !control<QLabel>(host, "loomAiMaterial")->isVisible(), "a historical image with the other image's digest remained reusable");
    dialog->reject();
    selectOwner(host, false);
    previewReuse(host, otherImage, false)->reject();
}

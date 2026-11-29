#include "ArrangementEditorDialog.hpp"
#include "GuiControlContract.hpp"
#include <QApplication>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void click(QWidget* widget) {
    const QPointF point = widget->rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, point, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, point, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &release);
}
void exercise(bool save) {
    ArrangementDefinition source; source.loop = true; source.steps = {{0, 1}, {1, 2}, {0, 3}};
    ArrangementEditorDialog dialog(source, 2, false);
    bool edited = false;
    QTimer::singleShot(25, &dialog, [&] {
        auto* table = dialog.findChild<QTableWidget*>();
        require(table && table->rowCount() == 3, "arrangement rows missing");
        for (int row : {1, 2, 0, 2, 1}) {
            auto* repeats = qobject_cast<QSpinBox*>(table->cellWidget(row, 1));
            require(repeats, "real repeats editor missing");
            click(repeats); repeats->setFocus();
            auto* editor = repeats->findChild<QLineEdit*>();
            require(editor, "repeats text editor missing");
            click(editor); editor->setFocus();
            QKeyEvent up(QEvent::KeyPress, Qt::Key_Up, Qt::NoModifier);
            QApplication::sendEvent(repeats, &up);
            require(table->currentRow() == row, "repeat interaction selected the wrong arrangement row");
            require(repeats->hasFocus() || editor->hasFocus(), "row selection stole focus from repeats editor");
        }
        edited = true;
        auto* buttons = dialog.findChild<QDialogButtonBox*>();
        require(buttons, "modal save/cancel buttons missing");
        buttons->button(save ? QDialogButtonBox::Save : QDialogButtonBox::Cancel)->click();
    });
    const int result = dialog.exec();
    require(edited, "modal editor was not exercised");
    require(result == (save ? QDialog::Accepted : QDialog::Rejected), "modal save/cancel result changed");
    require(source.steps[1].repeats == 2, "editing mutated the source before acceptance");
    if (save) {
        const auto editedResult = dialog.result();
        require(editedResult.action == ArrangementEditorDialog::Action::Save &&
            editedResult.definition.steps[0].repeats == 2 &&
            editedResult.definition.steps[1].repeats == 4 &&
            editedResult.definition.steps[2].repeats == 5,
            "saved typed arrangement differs from edited repeats");
    }
}
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { exercise(true); exercise(false); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}

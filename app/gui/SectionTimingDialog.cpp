#include "SectionTimingDialog.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

using jam2::metronome::MeterChange;
using jam2::metronome::MeterMap;

namespace {
QString grouping(const MeterChange& change)
{
    if (change.accents == 0) return QStringLiteral("0");
    if (!(change.accents & 1)) return QStringLiteral("mask %1").arg(change.accents);
    QStringList groups;
    int previous = 0;
    for (int i = 1; i <= change.beats; ++i) {
        if (i == change.beats || (change.accents & (1 << i))) {
            groups << QString::number(i - previous);
            previous = i;
        }
    }
    return groups.join('+');
}

int parseGrouping(const QString& value, int beats)
{
    const auto text = value.trimmed();
    if (text.isEmpty()) return 1;
    if (text == "0") return 0;
    if (text.startsWith("mask ")) {
        bool ok = false;
        int mask = text.mid(5).toInt(&ok);
        return ok ? mask : -1;
    }
    int mask = 0, index = 0;
    for (const auto& group : text.split('+')) {
        const int width = group.toInt();
        if (width <= 0 || width > beats - index) return -1;
        mask |= 1 << index;
        index += width;
    }
    return index == beats ? mask : -1;
}
}

SectionTimingDialog::SectionTimingDialog(QString name, int length,
    jam2::metronome::PatternSnapshot base, std::span<const MeterChange> changes, QWidget* parent)
    : QDialog(parent), base_(base), length_(length)
{
    setWindowTitle(tr("Timing map - Section %1").arg(name));
    setMinimumWidth(625);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Bar 1 uses the metronome settings (%1/%2 at %3 BPM). "
        "Each change lasts until the next row. Existing audio stays in place.")
        .arg(base.beats_per_bar).arg(base.beat_unit).arg(base.bpm), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    table_ = new QTableWidget(0, 6, this);
    table_->setObjectName("TimingChanges");
    table_->setHorizontalHeaderLabels({tr("From bar"), tr("BPM"), tr("Beats"), tr("Unit"),
        tr("Units/pulse"), tr("Grouping")});
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(table_);
    for (const auto& c : changes) append(c);
    auto* hint = new QLabel(tr("For 7/8 try 2+2+3. For 6/8 at dotted-quarter BPM choose 3 units per pulse "
        "and 3+3. Leave grouping blank for the first beat only, or enter 0 for no accents."), this);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    error_ = new QLabel(this);
    error_->setWordWrap(true);
    layout->addWidget(error_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    auto* add = buttons->addButton(tr("Add change"), QDialogButtonBox::ActionRole);
    add->setObjectName("AddTimingChange");
    auto* remove = buttons->addButton(tr("Remove row"), QDialogButtonBox::ActionRole);
    remove->setObjectName("RemoveTimingChange");
    connect(add, &QPushButton::clicked, this, [this] {
        MeterChange c{0, base_.bpm, base_.beats_per_bar, base_.beat_unit, base_.tempo_pulse_units};
        if (table_->rowCount()) c = read(table_->rowCount() - 1);
        if (++c.bar >= MeterMap::maxBeats || table_->rowCount() >= MeterMap::maxBeats - 1) return;
        if (c.accents < 0) c.accents = 1;
        append(c);
    });
    connect(remove, &QPushButton::clicked, this, [this] { table_->removeRow(table_->currentRow()); });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        std::vector<MeterChange> candidate;
        int beat = 0, bar = 0, width = base_.beats_per_bar;
        for (int row = 0; row < table_->rowCount(); ++row) {
            const auto c = read(row);
            beat += (c.bar - bar) * width;
            if (c.bar <= bar || beat >= length_ || c.beats % c.pulse ||
                c.accents < 0 || c.accents >= (1 << c.beats)) {
                table_->selectRow(row);
                error_->setText(tr("Check row %1. Bars must increase within this section. "
                    "Grouping must add up to the meter and the pulse must divide it.").arg(row + 1));
                return;
            }
            candidate.push_back(c);
            bar = c.bar;
            width = c.beats;
        }
        if (!MeterMap::valid(base_.beats_per_bar, candidate)) return;
        changes_ = std::move(candidate);
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

void SectionTimingDialog::append(MeterChange c)
{
    const int row = table_->rowCount();
    table_->insertRow(row);
    auto spin = [&](int col, int low, int high, int value) {
        auto* box = new QSpinBox(table_);
        box->setRange(low, high);
        box->setValue(value);
        table_->setCellWidget(row, col, box);
    };
    auto choices = [&](int col, std::initializer_list<int> items, int value) {
        auto* box = new QComboBox(table_);
        for (int v : items) box->addItem(QString::number(v), v);
        box->setCurrentIndex(box->findData(value));
        table_->setCellWidget(row, col, box);
    };
    spin(0, 2, MeterMap::maxBeats, c.bar + 1);
    spin(1, 1, 400, c.bpm);
    spin(2, 1, 16, c.beats);
    choices(3, {2,4,8,16}, c.unit);
    choices(4, {1,3}, c.pulse);
    auto* groups = new QLineEdit(c.accents == 1 ? QString{} : grouping(c), table_);
    groups->setMaxLength(40);
    table_->setCellWidget(row, 5, groups);
    table_->selectRow(row);
}

MeterChange SectionTimingDialog::read(int row) const
{
    const auto spin = [&](int col) { return static_cast<QSpinBox*>(table_->cellWidget(row, col))->value(); };
    const auto choice = [&](int col) {
        return static_cast<QComboBox*>(table_->cellWidget(row, col))->currentData().toInt();
    };
    return {spin(0) - 1, spin(1), spin(2), choice(3), choice(4),
        parseGrouping(static_cast<QLineEdit*>(table_->cellWidget(row, 5))->text(), spin(2))};
}

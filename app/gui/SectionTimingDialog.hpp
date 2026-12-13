#pragma once

#include "meter_map.hpp"
#include <QDialog>

class QLabel;
class QTableWidget;

class SectionTimingDialog final : public QDialog {
public:
    SectionTimingDialog(QString name, int length, jam2::metronome::PatternSnapshot base,
        std::span<const jam2::metronome::MeterChange> changes, QWidget* parent = nullptr);
    std::span<const jam2::metronome::MeterChange> changes() const { return changes_; }

private:
    void append(jam2::metronome::MeterChange c);
    jam2::metronome::MeterChange read(int row) const;
    QTableWidget* table_ = nullptr;
    QLabel* error_ = nullptr;
    jam2::metronome::PatternSnapshot base_;
    int length_ = 0;
    std::vector<jam2::metronome::MeterChange> changes_;
};

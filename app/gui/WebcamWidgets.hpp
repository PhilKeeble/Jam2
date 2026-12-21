#pragma once
#include "WebcamCapture.hpp"
#include <QWidget>
#include <QDialog>
#include <QMap>
#include <functional>
#include <optional>

class QVideoWidget;
class QCheckBox;
class QComboBox;
class QLabel;
class QVBoxLayout;
class QGridLayout;
class QPushButton;

namespace jam2::gui {
class WebcamImage final : public QWidget {
    Q_OBJECT
public:
    enum class Source { LocalPreview, Remote };
    explicit WebcamImage(Source source,QWidget* parent=nullptr);
    void setImage(QVideoFrame image);
    const QVideoFrame& image() const { return image_; }
protected:
    void paintEvent(QPaintEvent*) override;
private:
    const Source source_;
    QVideoFrame image_;
    QVideoWidget* surface_=nullptr;
};
class WebcamSettingsWidget final : public QWidget {
    Q_OBJECT
public:
    explicit WebcamSettingsWidget(video::Settings settings,QWidget* parent=nullptr,video::Capture* sharedCapture=nullptr);
    video::Settings settings() const;
    std::function<void(video::Settings)> onChanged;
protected:
    void hideEvent(QHideEvent*) override;
    void showEvent(QShowEvent*) override;
private:
    void changed();
    void refreshDevices();
    video::Capture* capture_;
    bool ownsCapture_;
    QCheckBox* enabled_;
    QComboBox* device_;
    QComboBox* quality_;
    WebcamImage* preview_;
    QLabel* status_;
};

struct WebcamPeerView {
    quint64 id=0;
    QString name;
    QVideoFrame image;
    QString detail;
};
// Owns presentation only. Moving the view never opens a device or changes encoding quality.
class WebcamViews final : public QObject {
public:
    explicit WebcamViews(QWidget& window);
    ~WebcamViews() override;
    QWidget* embeddedHost() const { return host_; }
    QWidget* floatingWindow() const;
    void setVideos(bool localEnabled,const QList<WebcamPeerView>& peers);
    void popOut();
    void dock();
    bool hasVideo() const { return any_; }
    std::function<void()> onSettings;
    std::function<void()> onRefresh;
private:
    bool eventFilter(QObject* watched,QEvent* event) override;
    void updateDockSpace();
    void updatePlacement();
    QWidget& window_;
    QWidget* host_;
    QWidget* panel_;
    QWidget* floating_;
    QGridLayout* tiles_;
    QCheckBox* selfPreview_;
    QList<WebcamPeerView> lastPeers_;
    bool localEnabled_=false, tilesDirty_=true;
    int columns_=0;
    QPushButton* pop_;
    QLabel* empty_;
    struct PeerTile { QWidget* container; WebcamImage* image; QLabel* label; };
    QMap<quint64,PeerTile> peers_;
    bool any_=false, detached_=false;
    std::optional<QMargins> dockSpace_;
};
} // namespace jam2::gui

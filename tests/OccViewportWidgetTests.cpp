#include "ui/OccViewportWidget.h"

#include <QApplication>
#include <QCoreApplication>
#include <QEventLoop>
#include <QMouseEvent>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace
{
int failures = 0;

void expect(bool condition, std::string_view message)
{
  if (!condition)
  {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

class RecordingViewportController final : public cceda::visualization::IViewportController
{
public:
  void attach(cceda::visualization::NativeWindowHandle window) override
  {
    attached = window != 0;
    ++attachCalls;
  }

  void resize() override
  {
    if (attached)
    {
      ++resizeCallsAfterAttach;
    }
  }

  void redraw() override {}
  void displayCurrentGeometry() override {}
  cceda::visualization::PreparedMeshPresentationPtr prepareMeshPresentation(
    const cceda::domain::MeshModel&,
    const std::vector<cceda::domain::MeshElementId>&,
    const std::optional<cceda::visualization::MeshQualityColoringRequest>&)
    const override
  {
    return {};
  }
  bool displayMeshPresentation(
    const cceda::visualization::PreparedMeshPresentationPtr&) override
  {
    return false;
  }
  void clearMeshPresentation() override {}
  void setMeshVisible(bool) override {}
  bool setIssueElementsOnly(
    cceda::domain::MeshRevision, bool) override { return false; }
  bool highlightMeshElement(
    cceda::domain::MeshRevision,
    cceda::domain::MeshElementId) override { return false; }
  void fitAll() override {}
  void setIsometric() override {}
  void setGeometryDisplayMode(cceda::visualization::GeometryDisplayMode mode) override
  {
    displayMode = mode;
  }
  void setGeometryTransparent(bool t) override
  {
    transparent = t;
  }
  std::optional<std::string> pickGeometryAt(int x, int y) override
  {
    lastPick = {x, y};
    return pickedId;
  }
  void highlight(cceda::domain::GeometryRevision, std::string_view) override {}
  void startRotation(int, int) override {}
  void rotate(int, int) override {}
  void pan(int, int) override {}
  void zoom(double) override {}

  bool attached = false;
  int attachCalls = 0;
  int resizeCallsAfterAttach = 0;
  cceda::visualization::GeometryDisplayMode displayMode =
    cceda::visualization::GeometryDisplayMode::Shaded;
  bool transparent = false;
  std::optional<std::pair<int, int>> lastPick;
  std::optional<std::string> pickedId = std::string("part-1");
};
}

int main(int argc, char* argv[])
{
  QApplication application(argc, argv);
  const auto controller = std::make_shared<RecordingViewportController>();
  cceda::ui::OccViewportWidget viewport(controller);
  viewport.resize(640, 480);

  QString emittedPick;
  QObject::connect(&viewport, &cceda::ui::OccViewportWidget::geometryPicked,
    &viewport, [&](const QString& id) { emittedPick = id; });

  viewport.show();
  QCoreApplication::processEvents(QEventLoop::AllEvents);

  expect(controller->attachCalls == 1,
         "the viewport attaches exactly once when first shown");
  expect(controller->resizeCallsAfterAttach >= 1,
         "the viewport resizes OCCT after the native window has been attached");

  QMouseEvent press(QEvent::MouseButtonPress, QPointF(120, 80), QPointF(120, 80),
    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, QPointF(121, 81), QPointF(121, 81),
    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&viewport, &press);
  QCoreApplication::sendEvent(&viewport, &release);
  expect(controller->lastPick.has_value() && emittedPick == "part-1",
    "a left-button click picks geometry and emits geometryPicked");

  emittedPick.clear();
  controller->lastPick.reset();
  QMouseEvent dragPress(QEvent::MouseButtonPress, QPointF(100, 100), QPointF(100, 100),
    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent dragRelease(QEvent::MouseButtonRelease, QPointF(150, 150), QPointF(150, 150),
    Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QCoreApplication::sendEvent(&viewport, &dragPress);
  QCoreApplication::sendEvent(&viewport, &dragRelease);
  expect(!controller->lastPick.has_value() && emittedPick.isEmpty(),
    "a dragged pointer release does not trigger geometry picking");

  return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

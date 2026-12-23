#include "AsyncQueue.hpp"

#include <utility>

using namespace Viewer::UI::Adapters;

void AsyncQueue::initialize(QQuickVtkItem* target) noexcept
{
    target_ = target;
}

void AsyncQueue::execute(Task task)
{
    dispatch_async(std::move(task));
}

void AsyncQueue::update() noexcept
{
    if (target_)
    {
        target_->forceUpdate();
    }
}

void AsyncQueue::dispatch_async(Task callback)
{
    if (target_)
    {
        target_->dispatch_async([task = std::move(callback)](vtkRenderWindow*, const auto&) {
            task();
        });
    }
}

#pragma once

#include "Backend/ThirdParty/QQuickVtkItem.h"

#include <QPointer>
#include <QtClassHelperMacros>

#include <functional>

namespace Viewer::UI::Adapters
{
    // The GUI thread submits work to a scene item owned by QML.
    class AsyncQueue
    {
        Q_DISABLE_COPY_MOVE(AsyncQueue)

    public:
        /**
         * Initializes underlying #target_ reference to delegate events to it.
         *
         * @param target VTK item which will handle events.
         */
        void initialize(QQuickVtkItem* target) noexcept;

    protected:
        using Task = std::function<void()>;

        /**
         * Ctor.
         */
        AsyncQueue() noexcept = default;

        /**
         * Dtor.
         */
        virtual ~AsyncQueue() noexcept = default;

        /**
         * Adds new callback task to an execution queue.
         *
         * @param task Callback to be executed.
         */
        void execute(Task task);

        /**
         * Forces the target renderer to update instantly.
         *
         * @see #QQuickVtkItem::forceUpdate()
         */
        void update() noexcept;

        void dispatch_async(Task callback);
        QPointer<QQuickVtkItem> target_;
    };
}

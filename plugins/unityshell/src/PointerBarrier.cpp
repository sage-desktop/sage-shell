// -*- Mode: C++; indent-tabs-mode: nil; tab-width: 2 -*-
/*
* Copyright (C) 2011 Canonical Ltd
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License version 3 as
* published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <X11/extensions/Xfixes.h>

#include "PointerBarrier.h"
#include <NuxCore/Logger.h>

namespace unity
{
namespace ui
{

namespace local
{
namespace
{
  bool is_selected_for = false;
}
}

PointerBarrierWrapper::PointerBarrierWrapper()
{
  direction = BOTH;
  last_event_ = 0;
  current_device_ = 0;
  last_y_ = 0;
  last_x_ = 0;
  active = false;
  smoothing = 75;
  smoothing_count_ = 0;
  smoothing_accum_ = 0;
  smoothing_handle_ = 0;
  max_velocity_multiplier = 1.0f;
  xi2_support = false;
}

PointerBarrierWrapper::~PointerBarrierWrapper()
{
  DestroyBarrier();

  if (smoothing_handle_)
    g_source_remove(smoothing_handle_);
}

void PointerBarrierWrapper::ConstructBarrier()
{
  if (active)
    return;

  Display *dpy = nux::GetGraphicsDisplay()->GetX11Display();

  if (!local::is_selected_for)
  {
    XFixesQueryExtension(dpy, &event_base_, &error_base_);

    int maj = 6, min = 0;
    XFixesQueryVersion(dpy, &maj, &min);

    if (maj == 6 && min == 0)
      XFixesSelectBarrierInput(dpy, DefaultRootWindow(dpy), 0xdeadbeef);
    else
      xi2_support = true;
    local::is_selected_for = true;
  }

  active = true;

  if (xi2_support) {
    barrier_ = XFixesCreatePointerBarrier(dpy,
                                          DefaultRootWindow(dpy),
                                          x1, y1,
                                          x2, y2,
                                          static_cast<int>(direction),
                                          0, NULL);
  } else {
    barrier_ = XFixesCreatePointerBarrierVelocity(dpy,
                                                  DefaultRootWindow(dpy),
                                                  x1, y1,
                                                  x2, y2,
                                                  static_cast<int>(direction),
                                                  threshold,
                                                  0,
                                                  NULL);

    nux::GraphicsDisplay::EventFilterArg event_filter;
    event_filter.filter = &PointerBarrierWrapper::HandleEventWrapper;
    event_filter.data = this;

    nux::GetGraphicsDisplay()->AddEventFilter(event_filter);
  }
}

void PointerBarrierWrapper::DestroyBarrier()
{
  if (!active)
    return;

  active = false;

  Display *dpy = nux::GetGraphicsDisplay()->GetX11Display();
  XFixesDestroyPointerBarrier(dpy, barrier_);

  if (!xi2_support)
    nux::GetGraphicsDisplay()->RemoveEventFilter(this);
}

void PointerBarrierWrapper::ReleaseBarrier(int event_id)
{
  if (xi2_support)
    XIBarrierReleasePointer(nux::GetGraphicsDisplay()->GetX11Display(), current_device_, barrier_, event_id);
  else
    XFixesBarrierReleasePointer(nux::GetGraphicsDisplay()->GetX11Display(), barrier_, event_id);
}

int GetEventVelocity(XIBarrierEvent* event)
{
  double dx, dy;
  double speed;
  unsigned int millis;

  dx = event->dx;
  dy = event->dy;

  millis = event->dtime;

  // Sometimes dtime is 0, if so we don't want to divide by zero!
  if (!millis)
    return 0;

  speed = sqrt(dx * dx + dy * dy) * 1000 / millis;

  return speed;
}

bool PointerBarrierWrapper::OwnsBarrierEvent(PointerBarrier const barrier) const
{
  return barrier_ == barrier;
}

bool PointerBarrierWrapper::HandleBarrierEvent(XIBarrierEvent* barrier_event)
{
  int velocity = GetEventVelocity(barrier_event);
  if (velocity > threshold)
  {
    ReleaseBarrier(barrier_event->eventid);
    return true;
  }
  if (!velocity)
    return true;

  smoothing_accum_ += velocity;
  smoothing_count_++;
  current_device_ = barrier_event->deviceid;
  last_x_ = barrier_event->root_x;
  last_y_ = barrier_event->root_y;
  last_event_ = barrier_event->eventid;

  if (!smoothing_handle_)
  {
    auto smoothing_cb = [](gpointer user_data) -> gboolean
    {
      PointerBarrierWrapper* self = (PointerBarrierWrapper*)user_data;
      self->EmitCurrentData();

      self->smoothing_handle_ = 0;
      return FALSE;
    };

    smoothing_handle_ = g_timeout_add(smoothing(), smoothing_cb, this);
  }
  return true;
}

void PointerBarrierWrapper::EmitCurrentData()
{
  if (smoothing_count_ <= 0)
    return;

  BarrierEvent::Ptr event (new BarrierEvent());
  event->x = last_x_;
  event->y = last_y_;
  event->velocity = std::min<int> (600 * max_velocity_multiplier, smoothing_accum_ / smoothing_count_);
  event->event_id = last_event_;

  barrier_event.emit(this, event);

  smoothing_accum_ = 0;
  smoothing_count_ = 0;
}

bool PointerBarrierWrapper::HandleEvent(XEvent xevent)
{
  if(xevent.type - event_base_ == XFixesBarrierNotify)
  {
    XFixesBarrierNotifyEvent *notify_event = (XFixesBarrierNotifyEvent *)&xevent;

    if (notify_event->barrier == barrier_ && notify_event->subtype == XFixesBarrierHitNotify)
    {
      last_x_ = notify_event->x;
      last_y_ = notify_event->y;
      last_event_ = notify_event->event_id;
      smoothing_accum_ += notify_event->velocity;
      smoothing_count_++;

      if (!smoothing_handle_)
      {
        auto smoothing_cb = [](gpointer user_data) -> gboolean
        {
          PointerBarrierWrapper* self = (PointerBarrierWrapper*)user_data;
          self->EmitCurrentData();

          self->smoothing_handle_ = 0;
          return FALSE;
        };

        smoothing_handle_ = g_timeout_add(smoothing(), smoothing_cb, this);
      }
    }

    return notify_event->barrier == barrier_;
  }

  return false;
}

bool PointerBarrierWrapper::HandleEventWrapper(XEvent event, void* data)
{
  PointerBarrierWrapper* wrapper = (PointerBarrierWrapper*)data;
  return wrapper->HandleEvent(event);
}

}
}

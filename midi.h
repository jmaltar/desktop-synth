#ifndef MIDI_H
#define MIDI_H

#include "portmidi.h"
#include <functional>
#include <string>

#include "keyboard.h"


namespace midi {

void init();
void list_devices();
PortMidiStream* open_stream(int device_id);
void terminate(PortMidiStream* stream);

void loop(PortMidiStream* stream,
          const std::function<void(const PmEvent&)>& cb,
          const KeyboardCallback& k_cb,
          const std::function<void(int, const std::string&)>& on_disconnect = nullptr,
          const std::function<void(int, const std::string&)>& on_connect = nullptr);

void log_event(const PmEvent& ev);
PortMidiStream* factory();
};



#endif
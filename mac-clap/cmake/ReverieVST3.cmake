include(FetchContent)

if(CMAKE_VERSION VERSION_LESS 3.27)
    message(FATAL_ERROR "The VST3 build needs CMake 3.27 or later (clap-wrapper 0.18 sets policy CMP0149)")
endif()

# A guarded replacement in an adapter source: the configure fails when the text is missing, so a new clap-wrapper
# is reviewed rather than silently built.
function(reverie_patch text old new what)
    string(FIND "${${text}}" "${old}" offset)
    if(offset EQUAL -1)
        message(FATAL_ERROR "Review ${what} for this version of clap-wrapper")
    endif()
    string(REPLACE "${old}" "${new}" patched "${${text}}")
    set(${text} "${patched}" PARENT_SCOPE)
endfunction()

# The adapter uses CLAP 1.2.10 headers. The instrument uses its vendored ABI.
FetchContent_Declare(reverie_adapter_clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG 195b42a004144fab0b3cf95e9c067187d15365b7)
FetchContent_MakeAvailable(reverie_adapter_clap)

# clap-wrapper builds the SDK sources it uses. Skip the SDK's example projects.
FetchContent_Declare(reverie_vst_sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG 9fad9770f2ae8542ab1a548a68c1ad1ac690abe0
    GIT_SUBMODULES base public.sdk pluginterfaces cmake
    SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(reverie_vst_sdk)
set(VST3_SDK_ROOT "${reverie_vst_sdk_SOURCE_DIR}")

FetchContent_Declare(reverie_clap_wrapper
    GIT_REPOSITORY https://github.com/free-audio/clap-wrapper.git
    GIT_TAG c3a2531a5e66572b4246fc64271e2103d0de37bb)
FetchContent_MakeAvailable(reverie_clap_wrapper)
target_compile_definitions(clap-wrapper-shared-detail PRIVATE STATICALLY_LINKED_CLAP_ENTRY=1)
# clap-wrapper asks MSVC for the static runtime in its own folder only; every other part of the module uses the
# default DLL runtime, and MSVC refuses to link the two.
set_property(TARGET clap-wrapper-shared-detail PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

add_reverie_editor(ReverieVST3 HdslavePanelView_reverie_vst3)
target_add_vst3_wrapper(TARGET ReverieVST3 OUTPUT_NAME Reverie
    BUNDLE_IDENTIFIER com.hdslave.desktop.reverie.vst3
    BUNDLE_VERSION ${DESKTOP_VERSION}
    WINDOWS_FOLDER_VST3 TRUE
    ASSET_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/vst3")
set_target_properties(ReverieVST3 PROPERTIES PREFIX "")
# The shell's editor knows which format carries it (desktop_wrapper.cpp, REVERIE_VST3).
target_compile_definitions(ReverieVST3 PRIVATE REVERIE_VST3=1)
if(APPLE)
    # Export the VST3 entry points alone. The SDK and fmt code linked in has weak symbols, which dyld would
    # otherwise share with another plug-in's copies in the same host.
    target_link_options(ReverieVST3 PRIVATE "LINKER:-exported_symbol,_GetPluginFactory"
        "LINKER:-exported_symbol,_bundleEntry" "LINKER:-exported_symbol,_bundleExit")
endif()

# The adapter accepts any sample rate at setup and only discovers an unsupported
# rate when the host activates the synth. Report the engine's limit during setup.
set(adapter_target ReverieVST3-clap-wrapper-vst3-lib)
set(adapter_src "${reverie_clap_wrapper_SOURCE_DIR}/src")
target_compile_definitions(ReverieVST3 PRIVATE REVERIE_VST3_INPUT=1)

# Both adapter translation units must see the same private class layout.
set(header_src "${adapter_src}/detail/vst3/process.h")
file(READ "${header_src}" adapter_header)
set(event_vector "std::vector<clap_multi_event_t> _events;")
string(FIND "${adapter_header}" "${event_vector}" vector_offset)
if(vector_offset EQUAL -1)
    message(FATAL_ERROR "Review the VST3 input-event storage for this version of clap-wrapper")
endif()
string(REPLACE "${event_vector}" "reverie::Vst3EventBuffer<clap_multi_event_t> _events;" adapter_header "${adapter_header}")
string(REPLACE "#include \"../" "#include \"detail/" adapter_header "${adapter_header}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_process.h"
    CONTENT "#include \"vst3_event_buffer.h\"
${adapter_header}" @ONLY)
set(processor_src "${adapter_src}/wrapasvst3.cpp")
file(READ "${processor_src}" processor)
set(old_check "if (newSetup.symbolicSampleSize != Vst::kSample32)")
string(FIND "${processor}" "${old_check}" check_offset)
if(check_offset EQUAL -1)
    message(FATAL_ERROR "Review the VST3 sample-rate check for this version of clap-wrapper")
endif()
string(REPLACE "${old_check}"
    "if (!reverie::supportsSampleRate(newSetup.sampleRate) || newSetup.symbolicSampleSize != Vst::kSample32)"
    processor "${processor}")
string(REPLACE "\"detail/vst3/process.h\"" "\"reverie_vst3_process.h\"" processor "${processor}")

# The main-thread idle tick runs for the instance's whole life, not only while it is active: the editor's edits,
# a preset loaded on the panel and the deferred host notifications reach the plug-in and the host while the host
# keeps it inactive.
reverie_patch(processor [=[    if (result == kResultOk && !_plugin->_ext._params) setupParameters(_plugin->_plugin, nullptr);
  }
]=]
    [=[    if (result == kResultOk && !_plugin->_ext._params) setupParameters(_plugin->_plugin, nullptr);
  }
  if (result == kResultOk) _os_attached.on();
]=]
    "the VST3 idle attachment")
reverie_patch(processor [=[  if (!state)
  {
    _os_attached.off();
]=]
    [=[  if (!state)
  {
]=]
    "the VST3 idle attachment")

# The adapter ends the host edits still open only when the plug-in is really deactivated, the moment the plug-in is
# told. It ended them on every setActive(false), even when already inactive, without telling the plug-in: a drag that
# went on across a second deactivation then reached the host as plain values, not as an edit. And those ends never
# overwrite the queue to the controller: pushing onto a full queue empties it. An end that has no room waits for the
# edits queued before it, and the idle tick hands it on right after the last of those. Until then the queue is full,
# so nothing queued later can come before it. The whole deactivation holds the idle tick's lock: a host that
# deactivates off the main thread can't have the tick flush the plug-in's edits between its deactivate and these ends,
# or use the process adapter while it is deleted.
reverie_patch(processor [=[    if (_active)
    {
      _plugin->deactivate();
    }
    _active = false;
    delete _processAdapter;
    _processAdapter = nullptr;

    // if the plugin didn't emit GESTURE_END for parameters still being edited,
    // end those edits towards the host now - otherwise the stale ids would
    // suppress host parameter changes after reactivation
    for (auto id : _gesturedparameters)
    {
      onEndEdit(id);
    }
    _gesturedparameters.clear();]=]
    [=[    std::lock_guard<std::recursive_mutex> mainThreadGuard(_mainThreadLock);
    const bool wasActive = _active;
    if (_active)
    {
      _plugin->deactivate();
    }
    _active = false;
    delete _processAdapter;
    _processAdapter = nullptr;

    // if the plugin didn't emit GESTURE_END for parameters still being edited,
    // end those edits towards the host now - otherwise the stale ids would
    // suppress host parameter changes after reactivation
    if (wasActive)
    {
      for (auto id : _gesturedparameters)
      {
        if (!_queueToUI.tryPush(endEvent(id)))
        {
          // Full: it holds exactly the slots a full queue holds, all of them queued before this end.
          if (_endsAfterQueued.empty()) _queuedBeforeEnds = queueSlots(_queueToUI);
          _endsAfterQueued.push_back(id);
        }
      }
      _gesturedparameters.clear();
    }]=]
    "the edits ended at deactivation")
reverie_patch(processor [=[      case queueEvent::type_t::editend:
        endEdit(n._data._id);
        break;
    }]=]
    [=[      case queueEvent::type_t::editend:
        endEdit(n._data._id);
        break;
    }
    if (!_endsAfterQueued.empty() && --_queuedBeforeEnds == 0)
    {
      // Taken out first: the host's endEdit could deactivate the plug-in again and queue new waiting ends.
      const auto ends = std::move(_endsAfterQueued);
      _endsAfterQueued.clear();
      for (auto id : ends) endEdit(id);
    }]=]
    "the ends that waited for a full queue")

# A host may leave processing on but stop calling process (a suspended track): when no block has come for 100 ms,
# the idle tick flushes the editor's edits on the main thread. While blocks come it takes no lock: each block drains
# the editor's edits itself, and a flush between them would hold the audio thread up. A zero-sample process call
# while not processing, the SDK's way of handing over parameter changes then, is a flush rather than refused.
reverie_patch(processor [=[  if (_requestedFlush)
  {
    // Lock against ::process with a spin lock
    ClapWrapper::detail::shared::SpinLockGuard everLock(_processOrFlushLock);
    // Lock against setProcess with a mutex
    std::lock_guard lock(_processingLock);

    _requestedFlush = false;
    if (!_processing || !_processEverCalled)
    {]=]
    [=[  if (_requestedFlush && (!_processing || !_processEverCalled || blocksStopped()))
  {
    // Lock against ::process with a spin lock
    ClapWrapper::detail::shared::SpinLockGuard everLock(_processOrFlushLock);
    // Lock against setProcess with a mutex
    std::lock_guard lock(_processingLock);

    _requestedFlush = false;
    if (!_processing || !_processEverCalled || blocksStopped())
    {]=]
    "the VST3 idle flush")
reverie_patch(processor "  _processEverCalled = true;\n"
    "  _processEverCalled = true;\n  _lastProcessMs.store(os::getTickInMS());\n  _requestedFlush = false;  // this block drains the editor's edits\n"
    "the VST3 idle flush")
reverie_patch(processor [=[  if (!_active || !_processing)
  {
    silenceOutputBuffers(data);
    return kNotInitialized;
  }

  ClapWrapper::detail::shared::SpinLockGuard spinLock(_processOrFlushLock);

  auto thisFn = _plugin->AlwaysAudioThread();
]=]
    [=[  if (_active && !_processing && data.numSamples == 0 && _processAdapter)
  {
    ClapWrapper::detail::shared::SpinLockGuard spinLock(_processOrFlushLock);
    auto thisFn = _plugin->AlwaysAudioThread();
    this->_processAdapter->process(data);
    return kResultOk;
  }
  if (!_active || !_processing)
  {
    silenceOutputBuffers(data);
    return kNotInitialized;
  }

  ClapWrapper::detail::shared::SpinLockGuard spinLock(_processOrFlushLock);

  auto thisFn = _plugin->AlwaysAudioThread();
]=]
    "the VST3 process entry")

# After a state load the host's next preset selector value is where its selector stands, not a preset to load. The
# guard lasts the first two seconds of audio the host processes after the load, at any block size and sample rate
# (the host may set the rate after the load): a host that sends the selector only when the user picks no longer loses
# the first pick after a project opens.
reverie_patch(processor "    _presetLoadRequest.store(kAdoptNextPresetValue);"
    "    _selectorMovedTo.store(-1);\n    _adoptNanosLeft.store(2000000000);\n    _presetLoadRequest.store(kAdoptNextPresetValue);"
    "the VST3 preset adoption")
reverie_patch(processor "  _plugin->setSampleRate(newSetup.sampleRate);"
    "  _plugin->setSampleRate(newSetup.sampleRate);\n  _adoptRate.store(newSetup.sampleRate);" "the VST3 preset adoption")
reverie_patch(processor [=[    if (current == kAdoptNextPresetValue)
    {]=]
    [=[    if (current == kAdoptNextPresetValue && _adoptNanosLeft.load() > 0)
    {]=]
    "the VST3 preset adoption")
# The window is counted after each block, so the block that uses it up still adopts and a block of any length
# adopts when the window was open at its start. It is left armed when it closes: the next value, finding it closed,
# is an ordinary pick and replaces it.
reverie_patch(processor [=[  this->_processAdapter->process(data);
  return kResultOk;
}]=]
    [=[  this->_processAdapter->process(data);
  if (data.numSamples > 0 && _presetLoadRequest.load(std::memory_order_relaxed) == kAdoptNextPresetValue &&
      _adoptNanosLeft.load(std::memory_order_relaxed) > 0)
  {
    const double rate = _adoptRate.load(std::memory_order_relaxed);
    if (rate > 0.0)
      _adoptNanosLeft.fetch_sub(static_cast<int64_t>(data.numSamples * 1.0e9 / rate));
  }
  return kResultOk;
}]=]
    "the VST3 preset adoption")

# A preset picked on the plug-in's own panel moves the host's selector, and the host takes some blocks to follow. A
# host that sends the selector in every block meanwhile still sends the programs it showed before, the panel's earlier
# picks among them: none is a new pick, and none is loaded over the panel's. Values other than the one moved to are
# passed over until the host sends that one, or for a second. A host value that is the preset in effect withdraws an
# older request still waiting to load.
reverie_patch(processor [=[  param.setNormalized(normalized);
  if (componentHandler)]=]
    [=[  // Only arm the settle wait when the selector actually moves for a plug-in-originated pick.
  if (_hostPick.exchange(-1) != static_cast<int64_t>(index))
  {
    _selectorSettleUntil.store(os::getTickInMS() + 1000);
    _selectorMovedTo.store(static_cast<int64_t>(index));
  }
  param.setNormalized(normalized);
  if (componentHandler)]=]
    "the VST3 preset selector")
reverie_patch(processor [=[  const auto requested = static_cast<int64_t>(presetIndex);
  auto current = _presetLoadRequest.load();]=]
    [=[  const auto requested = static_cast<int64_t>(presetIndex);
  if (auto moved = _selectorMovedTo.load(); moved >= 0)
  {
    if (requested != moved && os::getTickInMS() < _selectorSettleUntil.load()) return;
    _selectorMovedTo.compare_exchange_strong(moved, -1);
  }
  auto current = _presetLoadRequest.load();]=]
    "the VST3 preset selector")
reverie_patch(processor [=[        if (_presetIndex->presetAt(index, entry))
        {
          _plugin->loadPresetFromLocation(entry.locationKind,
                                          entry.location.empty() ? nullptr : entry.location.c_str(),
                                          entry.loadKey.empty() ? nullptr : entry.loadKey.c_str());
        }]=]
    [=[        if (_presetIndex->presetAt(index, entry))
        {
          _hostPick.store(static_cast<int64_t>(index));
          _plugin->loadPresetFromLocation(entry.locationKind,
                                          entry.location.empty() ? nullptr : entry.location.c_str(),
                                          entry.loadKey.empty() ? nullptr : entry.loadKey.c_str());
          _hostPick.store(-1);
        }]=]
    "the VST3 preset selector")
reverie_patch(processor [=[    if (requested == _presetIndexInEffect.load(std::memory_order_relaxed))
    {
      return;
    }]=]
    [=[    if (requested == _presetIndexInEffect.load(std::memory_order_relaxed))
    {
      // The host's latest value is the preset in effect: an older request it sent is withdrawn.
      if (current >= 0 && !_presetLoadRequest.compare_exchange_weak(current, kNoPresetRequest)) continue;
      return;
    }]=]
    "the VST3 preset selector")

# A second createView while the first view lives returns that view with a reference for the caller, as COM
# requires; the adapter handed it over without one, so the host's two releases freed it under the first.
reverie_patch(processor [=[    clearContextMenu();
    if (_wrappedview == nullptr)
    {]=]
    [=[    if (_wrappedview != nullptr)
    {
      _wrappedview->addRef();
      return _wrappedview;
    }
    clearContextMenu();
    if (_wrappedview == nullptr)
    {]=]
    "the VST3 view creation")

# A MIDI controller's channel is checked: a host asking about a channel past 16 is told there is no mapping, rather
# than reading past the table.
reverie_patch(processor "  if (busIndex == 0)  // && channel == 0) // && midiControllerNumber == Vst::kCtrlVolume)"
    "  if (busIndex == 0 && channel >= 0 && channel < _numMidiChannels && channel < 16)"
    "the VST3 MIDI controller lookup")

# The members those patches use. Both files that see the class's layout (the processor, and the entry that constructs
# it) are compiled from copies beside this header, so they include it rather than the original.
set(class_src "${adapter_src}/wrapasvst3.h")
file(READ "${class_src}" class)
# The audio thread's edits to the controller go in only when the queue has room: a full queue refuses them (Reverie
# tries again) instead of being emptied.
reverie_patch(class "  static FUnknown *createInstance(void *context);"
    [=[  static FUnknown *createInstance(void *context);
  bool tryQueueEdit(const queueEvent &edit) { return _queueToUI.tryPush(edit); }]=]
    "the VST3 controller edit queue")
reverie_patch(class "  std::atomic<int64_t> _presetIndexInEffect{-1};"
    [=[  std::atomic<int64_t> _presetIndexInEffect{-1};

  // Reverie: when the host's last block came, and whether blocks have stopped coming; the audio after a state load
  // in which the selector is adopted (in nanoseconds of audio) and the rate it is counted at; the preset the host
  // asked for last; the selector index the plug-in's own pick moved to, and until when other values are not a pick.
  std::atomic<uint64_t> _lastProcessMs{0};
  bool blocksStopped() const { return os::getTickInMS() >= _lastProcessMs.load() + 100; }
  std::atomic<int64_t> _adoptNanosLeft{0};
  std::atomic<double> _adoptRate{48000.0};
  std::atomic<int64_t> _hostPick{-1};
  std::atomic<int64_t> _selectorMovedTo{-1};
  std::atomic<uint64_t> _selectorSettleUntil{0};

  // Reverie: the edits a deactivation ended while the queue to the controller was full, and how many queued events
  // the idle tick hands on before them. Both are used under _mainThreadLock only.
  template <typename T, uint32_t Q>
  static constexpr uint32_t queueSlots(const ClapWrapper::detail::shared::fixedqueue<T, Q> &) { return Q - 1; }
  std::vector<clap_id> _endsAfterQueued;
  uint32_t _queuedBeforeEnds = 0;]=]
    "the VST3 wrapper's members")
set(entry_src "${adapter_src}/wrapasvst3_entry.cpp")
file(READ "${entry_src}" entry)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wrapasvst3.h" CONTENT "${class}" @ONLY)
set(adapted_entry "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_entry.cpp")
file(CONFIGURE OUTPUT "${adapted_entry}" CONTENT "${entry}" @ONLY)

set(adapted_processor "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_processor.cpp")
file(CONFIGURE OUTPUT "${adapted_processor}" CONTENT "#include <algorithm>\n#include \"sample_rate.h\"\n${processor}" @ONLY)

# Reverie does not consume per-note expression events. The adapter's lookup
# table for them otherwise grows on every note-on until it receives NOTE_END.
# Normal VST3 note events already carry their full address into the instrument.
set(events_src "${adapter_src}/detail/vst3/process.cpp")
file(READ "${events_src}" events)
set(track_note "addToActiveNotes(&n.note);")
string(FIND "${events}" "${track_note}" track_offset)
if(track_offset EQUAL -1)
    message(FATAL_ERROR "Review VST3 note-expression tracking for this version of clap-wrapper")
endif()
string(REPLACE "${track_note}" "" events "${events}")

# Turn each point of an instrument parameter queue into a CLAP event. Leave
# wrapper-owned preset selection and MIDI controller translation on their own
# paths. CLAP will consume the ordinary points at the samples chosen by the host.
set(last_parameter_point [=[          if (k->getPoint(nums - 1, offset, value) == kResultOk)
          {
            clap_multi_event_t n;
            n.param.header.type = CLAP_EVENT_PARAM_VALUE;]=])
set(all_parameter_points [=[          for (int32 point = 0; point < nums; ++point)
          {
            if (k->getPoint(point, offset, value) != kResultOk) continue;
            clap_multi_event_t n;
            n.param.header.type = CLAP_EVENT_PARAM_VALUE;]=])
string(FIND "${events}" "${last_parameter_point}" automation_offset)
if(automation_offset EQUAL -1)
    message(FATAL_ERROR "Review the VST3 parameter queue conversion for this version of clap-wrapper")
endif()
string(REPLACE "${last_parameter_point}" "${all_parameter_points}" events "${events}")

# Retain every ordinary point and the adapter's existing note/MIDI allowance.
# Sorted offsets address stable event bodies until the whole process call returns.
set(old_event_reserve [=[  _events.reserve(8192);
  _eventindices.clear();
  _eventindices.reserve(_events.capacity());]=])
set(new_event_reserve [=[  const size_t points = size_t(std::min<uint32_t>(numSamples, 4096)) * ((ext_params ? ext_params->count(plugin) : 0) + 4);
  _events.prepare(8192, points);
  _eventindices.clear();
  _eventindices.reserve(8192 + points);]=])
string(FIND "${events}" "${old_event_reserve}" reserve_offset)
if(reserve_offset EQUAL -1)
    message(FATAL_ERROR "Review the VST3 event reservation for this version of clap-wrapper")
endif()
string(REPLACE "${old_event_reserve}" "${new_event_reserve}" events "${events}")
string(REGEX REPLACE "_eventindices\\.push_back\\(_events\\.size\\(\\)\\);[ \t\r\n]*_events\\.push_back\\(n\\);"
    "_eventindices.push_back(_events.append(n));" events "${events}")
string(REPLACE "self->_events.size()" "self->_eventindices.size()" events "${events}")
string(REPLACE "&(self->_events[realindex].header)" "self->_events.at(realindex)" events "${events}")
string(REPLACE "_events[a].header.time" "_events.at(a)->time" events "${events}")
string(REPLACE "_events[b].header.time" "_events.at(b)->time" events "${events}")
# The MIDI controllers the host maps to parameters (mod wheel, sustain, pitch bend, CC 120 - 127): each point is one
# MIDI message, and the CLAP build hears every message.
reverie_patch(events [=[          if (k->getPoint(nums - 1, offset, value) == kResultOk)
          {
            // create MIDI event]=]
    [=[          for (int32 point = 0; point < nums; ++point)
          {
            if (k->getPoint(point, offset, value) != kResultOk) continue;
            // create MIDI event]=]
    "the VST3 MIDI controller conversion")

# A controller's normalized value is rounded to its MIDI value, not truncated: a host whose values pass through
# single precision (127 / 127 as 0.99999994) sent every CC one low, and a centred bend as 8191.
foreach(old IN ITEMS "n.midi.data[1] = param->asClapValue(value);" "auto val = (uint16_t)param->asClapValue(value);"
               "n.midi.data[2] = param->asClapValue(value);")
    string(REPLACE "param->asClapValue(value)"
        "std::lround(std::clamp(param->asClapValue(value), 0.0, double(param->getInfo().stepCount)))" new "${old}")
    reverie_patch(events "${old}" "${new}" "the VST3 controller values")
endforeach()

# On one sample, parameter and controller points come before notes, as a DAW means them: automation drawn at a
# note's start shapes that note, and an All Notes Off sent with a note-on at a loop's start does not silence it.
reverie_patch(events [=[  processInputEvents(_vstdata->inputEvents);

  if (_vstdata->inputParameterChanges)]=]
    [=[  if (_vstdata->inputParameterChanges)]=]
    "the VST3 event order")
reverie_patch(events [=[  sortEventIndices();

  bool doProcess = true;]=]
    [=[  processInputEvents(_vstdata->inputEvents);

  sortEventIndices();

  bool doProcess = true;]=]
    "the VST3 event order")

# A host's bar position alone is no song position: CLAP's beat timeline means song_pos_beats is valid.
reverie_patch(events [=[        ((_vstdata->processContext->state & Vst::ProcessContext::kBarPositionValid)
             ? CLAP_TRANSPORT_HAS_BEATS_TIMELINE
             : 0) |]=]
    "" "the VST3 transport conversion")

# The output is never flagged silent. The adapter marks the host's buffers silent while it is inactive and never
# cleared the flags again, so a host that keeps its buffer records could go on muting the instrument.
reverie_patch(events [=[    if (doProcess)
      _plugin->process(_plugin, &_processData);]=]
    [=[    if (doProcess)
    {
      _plugin->process(_plugin, &_processData);
      for (auto i = 0U; i < outbusses; ++i) _vstdata->outputs[i].silenceFlags = 0;
    }]=]
    "the VST3 output silence flags")

# A long drag can fill the queue to the controller before the host's idle tick runs. Pushing onto a full queue empties
# it: the drag's begin went with it, and the host was told an end for an edit it never saw begin. The gesture's begin,
# its values and its end go to the controller only when the queue has room. Otherwise the process adapter refuses the
# event, and Reverie tries it again. The adapter counts a gesture as begun or ended only once its event is queued.
reverie_patch(events [=[        if (std::find(_gesturedParameters->begin(), _gesturedParameters->end(), param_id) !=
            _gesturedParameters->end())
        {
          if (_automation) _automation->onPerformEdit(ev);
        }]=]
    [=[        const bool toController = _automation &&
            std::find(_gesturedParameters->begin(), _gesturedParameters->end(), param_id) != _gesturedParameters->end();
        if (toController && !static_cast<ClapAsVst3 *>(_automation)->tryQueueEdit(valueEvent(ev)))
          return false;]=] "the VST3 edit values")
reverie_patch(events [=[        _gesturedParameters->push_back(param->getInfo().id);
        if (_automation) _automation->onBeginEdit(param->getInfo().id);]=]
    [=[        const auto id = param->getInfo().id;
        if (_automation && !static_cast<ClapAsVst3 *>(_automation)->tryQueueEdit(beginEvent(id)))
          return false;
        _gesturedParameters->push_back(id);]=] "the VST3 gesture start")
reverie_patch(events [=[        auto n =
            std::remove(_gesturedParameters->begin(), _gesturedParameters->end(), param->getInfo().id);
        if (n != _gesturedParameters->end())
        {
          _gesturedParameters->erase(n, _gesturedParameters->end());
          if (_automation) _automation->onEndEdit(param->getInfo().id);
        }]=]
    [=[        const auto id = param->getInfo().id;
        auto first = std::find(_gesturedParameters->begin(), _gesturedParameters->end(), id);
        if (first != _gesturedParameters->end())
        {
          if (_automation && !static_cast<ClapAsVst3 *>(_automation)->tryQueueEdit(endEvent(id)))
            return false;
          _gesturedParameters->erase(std::remove(first, _gesturedParameters->end(), id), _gesturedParameters->end());
        }]=] "the VST3 gesture end")

# Preserve upstream relative includes without putting its process.h ahead of the Windows SDK.
string(REPLACE "#include \"" "#include \"detail/vst3/" events "${events}")
# Both the process adapter and the idle flush pass their owning ClapAsVst3 as the automation receiver.
string(PREPEND events "#include \"wrapasvst3.h\"\n")
string(REPLACE "\"detail/vst3/process.h\"" "\"reverie_vst3_process.h\"" events "${events}")
set(adapted_events "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_events.cpp")
file(CONFIGURE OUTPUT "${adapted_events}" CONTENT "${events}" @ONLY)
# IPlugView::removed() means the host's window is going: the plug-in must take its view out of it. The adapter left
# the panel in that window, drawing, until the host released the view object; it is destroyed there now, and
# attached() makes a new one at the size the old one had. A host that attaches without asking the size first gets
# the panel at its own size, and the view's rectangle no longer grows by a pixel.
set(view_src "${adapter_src}/detail/vst3/plugview.cpp")
file(READ "${view_src}" view)
reverie_patch(view [=[  releaseAdditionalReferences();
  _attached = false;
  _window.ptr = nullptr;
  return kResultOk;]=]
    [=[  releaseAdditionalReferences();
  if (_created)
  {
    _extgui->destroy(_plugin);
    _created = false;
  }
  _attached = false;
  _window.ptr = nullptr;
  return kResultOk;]=]
    "the VST3 view removal")
reverie_patch(view [=[    uint32_t w = _rect.getWidth();
    uint32_t h = _rect.getHeight();
    if (_extgui->adjust_size(_plugin, &w, &h))
    {
      _rect.right = _rect.left + w + 1;
      _rect.bottom = _rect.top + h + 1;
    }]=]
    [=[    uint32_t w = _rect.getWidth();
    uint32_t h = _rect.getHeight();
    if ((w == 0 || h == 0) && !_extgui->get_size(_plugin, &w, &h)) w = h = 0;
    if (_extgui->adjust_size(_plugin, &w, &h))
    {
      _rect.right = _rect.left + w;
      _rect.bottom = _rect.top + h;
    }]=]
    "the VST3 view attachment")
string(REPLACE "#include \"" "#include \"detail/vst3/" view "${view}")
set(adapted_view "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_view.cpp")
file(CONFIGURE OUTPUT "${adapted_view}" CONTENT "${view}" @ONLY)

# The pitch-bend controller rests at the centre, so a host that resets controllers to their defaults leaves the
# pitch alone rather than bending it a whole range down.
set(parameter_src "${adapter_src}/detail/vst3/parameter.cpp")
file(READ "${parameter_src}" parameter)
reverie_patch(parameter [=[    v.stepCount = 16383;]=]
    [=[    v.stepCount = 16383;
    v.defaultNormalizedValue = 8192.0 / 16383.0;]=]
    "the VST3 pitch-bend default")
string(REPLACE "#include \"" "#include \"detail/vst3/" parameter "${parameter}")
set(adapted_parameter "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_parameter.cpp")
file(CONFIGURE OUTPUT "${adapted_parameter}" CONTENT "${parameter}" @ONLY)

get_target_property(adapter_sources ${adapter_target} SOURCES)
list(REMOVE_ITEM adapter_sources "${processor_src}" "${events_src}" "${view_src}" "${parameter_src}" "${entry_src}")
set_property(TARGET ${adapter_target} PROPERTY SOURCES ${adapter_sources} "${adapted_processor}" "${adapted_events}"
    "${adapted_view}" "${adapted_parameter}" "${adapted_entry}")
target_include_directories(${adapter_target} PRIVATE "${adapter_src}" "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake" "${DESKTOP_DIR}")

# SetWindowLongW takes a 32-bit value. On a 64-bit Windows load the window procedure does not fit, and the
# 20 ms timer then jumps to the truncated address. The same call as Slink's adapter.
if(WIN32)
    set(windows_src "${adapter_src}/detail/os/windows.cpp")
    file(READ "${windows_src}" windows_cpp)
    reverie_patch(windows_cpp
        "  _msgWin = CreateWindowExW(0, className.c_str(), NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, 0, 0);\n  SetWindowLongW(_msgWin, GWLP_WNDPROC, (LONG_PTR)&Wndproc);"
        "  _msgWin = CreateWindowExW(0, className.c_str(), NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, ghInst, 0);\n  SetWindowLongPtrW(_msgWin, GWLP_WNDPROC, (LONG_PTR)&Wndproc);"
        "the Windows message-window procedure")
    string(REPLACE "#include \"osutil.h\"" "#include \"detail/os/osutil.h\"" windows_cpp "${windows_cpp}")
    string(REPLACE "#include \"fs.h\"" "#include \"detail/os/fs.h\"" windows_cpp "${windows_cpp}")
    string(REPLACE "#include \"osutil_windows.h\"" "#include \"detail/os/osutil_windows.h\"" windows_cpp "${windows_cpp}")
    set(adapted_windows "${CMAKE_CURRENT_BINARY_DIR}/reverie_vst3_windows.cpp")
    file(CONFIGURE OUTPUT "${adapted_windows}" CONTENT "${windows_cpp}" @ONLY)
    get_target_property(adapter_sources ${adapter_target} SOURCES)
    list(FIND adapter_sources "${windows_src}" windows_at)
    if(windows_at EQUAL -1)
        message(FATAL_ERROR "Review where clap-wrapper compiles windows.cpp")
    endif()
    list(REMOVE_AT adapter_sources ${windows_at})
    set_property(TARGET ${adapter_target} PROPERTY SOURCES ${adapter_sources} "${adapted_windows}")
endif()

# The VST3 against the CLAP, sample for sample at many block sizes, and both editors under a host's events.
add_executable(vst3_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/vst3_test.cpp" "${VST3_SDK_ROOT}/pluginterfaces/base/funknown.cpp")
target_include_directories(vst3_test PRIVATE "${VST3_SDK_ROOT}" "${CLAP_INCLUDE_DIR}")
if(APPLE)
    target_sources(vst3_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/vst3_view_macos.mm")
    target_link_libraries(vst3_test PRIVATE "-framework CoreFoundation" "-framework Cocoa")
elseif(MINGW)
    target_link_options(vst3_test PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(vst3_automation_test "${CMAKE_CURRENT_SOURCE_DIR}/tests/vst3_automation.cpp")
target_include_directories(vst3_automation_test PRIVATE "${VST3_SDK_ROOT}")
if(APPLE)
    target_link_libraries(vst3_automation_test PRIVATE "-framework CoreFoundation")
endif()

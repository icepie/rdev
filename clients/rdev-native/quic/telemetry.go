package main

/*
#include <stdlib.h>
#include <stdint.h>
*/
import "C"

import (
	"context"
	"encoding/json"
	"sync"
	"unsafe"

	"rdev/internal/protocol"
	"rdev/internal/telemetry"
)

type telemetryState struct {
	mu        sync.Mutex
	collector *telemetry.Collector
}

var telemetryStates sync.Map

func telemetryStateFor(id C.uint64_t) *telemetryState {
	value, ok := telemetryStates.Load(uint64(id))
	if !ok {
		return nil
	}
	return value.(*telemetryState)
}

func telemetryJSON(message *protocol.Message) *C.char {
	data, err := json.Marshal(message)
	if err != nil {
		return nil
	}
	return C.CString(string(data))
}

//export nx_telemetry_start
func nx_telemetry_start() C.uint64_t {
	id := nextID.Add(1)
	telemetryStates.Store(id, &telemetryState{collector: telemetry.NewCollector()})
	return C.uint64_t(id)
}

//export nx_telemetry_stop
func nx_telemetry_stop(id C.uint64_t) {
	telemetryStates.Delete(uint64(id))
}

//export nx_telemetry_profile
func nx_telemetry_profile(id C.uint64_t) *C.char {
	state := telemetryStateFor(id)
	if state == nil {
		return nil
	}
	state.mu.Lock()
	profile := state.collector.Profile()
	profile.ClientFlavor = "nx"
	state.mu.Unlock()
	return telemetryJSON(&protocol.Message{Type: protocol.MsgHostProfile, HostProfile: profile})
}

//export nx_telemetry_collect
func nx_telemetry_collect(id C.uint64_t, interval C.int, detail C.int) *C.char {
	state := telemetryStateFor(id)
	if state == nil {
		return nil
	}
	state.mu.Lock()
	metrics := state.collector.Collect(int(interval), detail != 0)
	state.mu.Unlock()
	return telemetryJSON(&protocol.Message{Type: protocol.MsgHostMetrics, HostMetrics: metrics})
}

//export nx_telemetry_inspect
func nx_telemetry_inspect(id C.uint64_t, action *C.char, pid C.int32_t, requestID *C.char) *C.char {
	state := telemetryStateFor(id)
	if state == nil {
		return nil
	}
	request := &protocol.Message{InspectAction: C.GoString(action), InspectPID: int32(pid), RequestID: C.GoString(requestID)}
	result := &protocol.HostInspectResult{Action: request.InspectAction}
	state.mu.Lock()
	switch request.InspectAction {
	case "profile":
		result.Profile = state.collector.Profile()
		result.Profile.ClientFlavor = "nx"
	case "processes":
		list := state.collector.CollectProcesses(context.Background(), 300)
		result.Processes, result.Icons = list.Processes, list.Icons
		result.TotalCount, result.Restricted = list.TotalCount, list.Restricted
	case "process_detail":
		detail, icons, err := state.collector.ProcessDetail(context.Background(), request.InspectPID)
		if err != nil {
			result.Error = err.Error()
		} else {
			result.ProcessDetail, result.Icons = detail, icons
		}
	default:
		result.Error = "unsupported inspect action: " + request.InspectAction
	}
	state.mu.Unlock()
	return telemetryJSON(&protocol.Message{Type: protocol.MsgHostInspectResult, RequestID: request.RequestID, InspectResult: result})
}

//export nx_telemetry_free
func nx_telemetry_free(value *C.char) {
	if value != nil {
		C.free(unsafe.Pointer(value))
	}
}

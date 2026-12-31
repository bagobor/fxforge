# Talks to `fxtool mcp` the way a client does: a session of JSON-RPC lines
# in, one reply a line out. Run by ctest (see CMakeLists.txt).

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(COPY "${SOURCE_DIR}/samples" DESTINATION "${WORK_DIR}")
set(effect "${WORK_DIR}/samples/effects/arcane_burst.fxeffect")

set(session "")
macro(send line)
	string(APPEND session "${line}\n")
endmacro()
send([[{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"ctest","version":"1"}}}]])
send([[{"jsonrpc":"2.0","method":"notifications/initialized"}]])
send([[{"jsonrpc":"2.0","id":2,"method":"tools/list"}]])
send("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"describe_effect\",\"arguments\":{\"path\":\"${effect}\"}}}")
send("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\",\"params\":{\"name\":\"set_properties\",\"arguments\":{\"path\":\"${effect}\",\"edits\":[{\"track\":\"sparks\",\"id\":\"emitter.rate\",\"value\":321}]}}}")
send("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\",\"params\":{\"name\":\"get_properties\",\"arguments\":{\"path\":\"${effect}\",\"track\":\"sparks\",\"ids\":[\"emitter.rate\"]}}}")
send("{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\",\"params\":{\"name\":\"set_properties\",\"arguments\":{\"path\":\"${effect}\",\"edits\":[{\"track\":\"sparks\",\"id\":\"emitter.rate\",\"value\":5},{\"track\":\"sparks\",\"id\":\"emitter.bogus\",\"value\":1}]}}}")
send([[{"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"no_such_tool","arguments":{}}}]])
send([[this is not JSON]])
send([[{"jsonrpc":"2.0","id":8,"method":"no/such/method"}]])
send("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"simulate_effect\",\"arguments\":{\"path\":\"${effect}\"}}}")
send([[{"jsonrpc":"2.0","id":10,"method":"ping"}]])
send([[{"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"editor_sessions","arguments":{}}}]])
send([[{"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"editor_state","arguments":{"session":"nosuch","document":"D1"}}}]])
file(WRITE "${WORK_DIR}/session.jsonl" "${session}")

# away from any editor open on this machine
set(ENV{FXFORGE_RUNTIME_DIR} "${WORK_DIR}/run")
execute_process(COMMAND "${FXTOOL}" mcp
	INPUT_FILE "${WORK_DIR}/session.jsonl"
	OUTPUT_VARIABLE out
	RESULT_VARIABLE code)
if(NOT code EQUAL 0)
	message(FATAL_ERROR "fxtool mcp exited with ${code}")
endif()

# one reply a line: twelve requests and the parse error, nothing for the notification
string(REGEX MATCHALL "\n" newlines "${out}")
list(LENGTH newlines count)
if(NOT count EQUAL 13)
	message(FATAL_ERROR "expected 13 replies, got ${count}:\n${out}")
endif()

function(expect what)
	string(FIND "${out}" "${what}" at)
	if(at EQUAL -1)
		message(FATAL_ERROR "the session's output lacks: ${what}\n${out}")
	endif()
endfunction()
expect([["protocolVersion":"2025-06-18"]])
expect([["name":"fxforge"]])
expect([["name":"render_sheet"]])
expect([["name":"compare_effects"]])
expect([["name":"render_variants"]])
expect([["name":"effect_cost"]])
expect([["inputSchema"]])
expect("Arcane burst")
expect("321.0")
expect([["isError":true]])
expect("emitter.bogus")
expect("no tool called")
expect([["code":-32700]])
expect([["code":-32601]])
expect("maxParticles")
expect([["id":10,"jsonrpc":"2.0","result":{}]])
expect([["name":"editor_apply"]])
expect([=[\"sessions\": []]=])
expect("session_closed")

# a simulated track by its kind, and only for particles
execute_process(COMMAND "${FXTOOL}" call edit_tracks "{\"path\": \"${effect}\", \"ops\": [{\"op\": \"add\", \"type\": \"particles\", \"simulation\": \"fluid\", \"name\": \"water\"}]}"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
	message(FATAL_ERROR "adding a fluid track failed: ${out}${err}")
endif()
execute_process(COMMAND "${FXTOOL}" get "${effect}" water emitter.simulation OUTPUT_VARIABLE out)
expect("fluid")
execute_process(COMMAND "${FXTOOL}" call edit_tracks "{\"path\": \"${effect}\", \"ops\": [{\"op\": \"add\", \"type\": \"mesh\", \"simulation\": \"fluid\"}]}"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(code EQUAL 0)
	message(FATAL_ERROR "a mesh track took a simulation")
endif()

# a parameter that a game can set, and one that links to nothing there is
execute_process(COMMAND "${FXTOOL}" call edit_parameters "{\"path\": \"${effect}\", \"parameters\": [{\"name\": \"power\", \"type\": \"number\", \"value\": 0.5, \"links\": [{\"track\": \"sparks\", \"property\": \"emitter.rate\"}]}]}"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT code EQUAL 0)
	message(FATAL_ERROR "adding a parameter failed: ${out}${err}")
endif()
expect("emitter.rate")
execute_process(COMMAND "${FXTOOL}" call edit_parameters "{\"path\": \"${effect}\", \"parameters\": [{\"name\": \"power\", \"links\": [{\"track\": \"sparks\", \"property\": \"emitter.bogus\"}]}]}"
	RESULT_VARIABLE code OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(code EQUAL 0)
	message(FATAL_ERROR "a parameter linked to a property that does not exist")
endif()

# the failed edit (id 6) must not have saved its first half
execute_process(COMMAND "${FXTOOL}" get "${effect}" sparks emitter.rate OUTPUT_VARIABLE rate)
string(STRIP "${rate}" rate)
if(NOT rate STREQUAL "321.0")
	message(FATAL_ERROR "emitter.rate is ${rate}, expected 321.0: a failed set_properties saved part of its edits")
endif()

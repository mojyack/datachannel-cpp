subdir('p2p')

datachannel = executable('datachannel',
  files(
    'p2p/net/mock-c2c/client.cpp',
    'test.cpp',
  ) + datachannel_files,
  dependencies : datachannel_deps,
)

stun_test = executable('stun-test',
  files('stun-test.cpp') + datachannel_ice_files,
  dependencies : datachannel_deps,
)
test('stun', stun_test)

sdp_test = executable('sdp-test',
  files('sdp-test.cpp') + datachannel_ice_files,
  dependencies : datachannel_deps,
)
test('sdp', sdp_test)

agent_test = executable('agent-test',
  files('agent-test.cpp', 'p2p/ice/agent.cpp') + datachannel_ice_files,
  dependencies : datachannel_deps,
)
test('agent', agent_test)

# disconnection detection relies on consent expiry (30s)
test('connection-host-only', datachannel, args : ['--host-only'], timeout : 120)
test('connection-stun', datachannel, timeout : 120, suite : 'online')

# optional interoperability test against libjuice
juice_dep = dependency('libjuice', required : false, allow_fallback : true)
if juice_dep.found()
  interop_test = executable('interop-test',
    files('interop.cpp', 'p2p/ice/agent.cpp') + datachannel_ice_files,
    dependencies : datachannel_deps + [juice_dep],
  )
  test('interop', interop_test, timeout : 120)
endif

# optional relay test against a local coturn
turnserver = find_program('turnserver', required : false)
if turnserver.found()
  turn_test = executable('turn-test',
    files('turn-test.cpp', 'p2p/ice/agent.cpp') + datachannel_ice_files,
    dependencies : datachannel_deps,
  )
  test('turn', turn_test, args : [turnserver], timeout : 120)
endif

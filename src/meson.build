subdir('net')
subdir('crypto')

datachannel_ice_files = files(
  'crypto/hmac.cpp',
  'crypto/sha.cpp',
  'ice/addr.cpp',
  'ice/sdp.cpp',
  'ice/stun.cpp',
  'ice/udp.cpp',
)

datachannel_files = files(
  'conn.cpp',
  'ice/agent.cpp',
) + datachannel_ice_files + netprotocol_files

datachannel_deps = netprotocol_deps + crypto_utils_deps

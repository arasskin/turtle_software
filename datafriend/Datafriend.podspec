Pod::Spec.new do |s|
  s.name = 'Datafriend'
  s.version = '0.1.0'
  s.summary = 'Independent native persistence and synchronous query views'
  s.homepage = 'https://github.com/arasskin/turtle_software'
  s.author = 'DrawDo contributors'
  s.license = { :type => 'EPL-1.0', :file => 'datafriend/NOTICE.md' }
  s.source = { :git => 'https://github.com/arasskin/turtle_software.git' }
  s.platform = :ios, '13.0'
  s.source_files = 'datafriend_*.h', 'containers_*.h', 'littlebear_*.h', 'datafriend_{db,engine,flush,identity,ipc,keychain,memory,network,queries,query,range,result,sync,vendor_aelmdb,vendor_ed25519,vendor_monocypher}.c'
  s.exclude_files = 'datafriend_web_*.h', 'datafriend_volume_*.h'
  s.public_header_files = 'datafriend_{db,c_api,core,network,identity,borrow,spaces,scopes,queries,engine,ipc,subscribe}.h'
  s.frameworks = 'Security', 'CoreFoundation'
  s.pod_target_xcconfig = {
    'GCC_C_LANGUAGE_STANDARD' => 'c99',
    'GCC_PREPROCESSOR_DEFINITIONS' => '$(inherited) MDB_HASH_SIZE=8 MDB_USE_POSIX_SEM=1',
    'HEADER_SEARCH_PATHS' => '$(inherited) "$(PODS_TARGET_SRCROOT)" "$(PODS_TARGET_SRCROOT)/third_party/monocypher" "$(PODS_TARGET_SRCROOT)/third_party/xxhash" "$(PODS_TARGET_SRCROOT)/third_party/aelmdb/src" "$(PODS_TARGET_SRCROOT)/third_party/unordered_dense/include"',
    'DEAD_CODE_STRIPPING' => 'NO'
  }
end

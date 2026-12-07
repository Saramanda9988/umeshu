Pod::Spec.new do |s|
  s.name = 'umeshu'
  s.version = '0.1.0'
  s.summary = 'Flutter bindings for the Umeshu game runtime.'
  s.homepage = 'https://github.com/Saramanda9988/umeshu'
  s.license = { :type => 'AGPL-3.0', :file => '../LICENSE' }
  s.author = 'Umeshu contributors'
  s.source = { :path => '.' }
  s.source_files = 'umeshu/Sources/umeshu/**/*.swift'
  s.dependency 'Flutter'
  s.platform = :ios, '15.0'
  s.pod_target_xcconfig = { 'DEFINES_MODULE' => 'YES' }
  s.swift_version = '5.0'
end

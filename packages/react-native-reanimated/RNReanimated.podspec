require 'json'

package = JSON.parse(File.read(File.join(__dir__, 'package.json')))

Pod::Spec.new do |s|
  s.name         = 'RNReanimated'
  s.version      = package['version']
  s.summary      = package['description']
  s.license      = package['license']
  s.homepage     = 'https://github.com/tian000/reanimated-rewrite'
  s.authors      = 'reanimated-rewrite'
  s.platforms    = { :ios => min_ios_version_supported }
  s.source       = { :path => '.' }

  s.dependency 'RNWorklets'
  s.source_files = '../core/include/**/*.{h,hpp}'
  s.pod_target_xcconfig = {
    'CLANG_CXX_LANGUAGE_STANDARD' => 'c++20',
    'HEADER_SEARCH_PATHS' => '"$(PODS_TARGET_SRCROOT)/../core/include"',
    'OTHER_CPLUSPLUSFLAGS' => '-Wall -Wextra -Werror -Wthread-safety -Wswitch-enum -Wshadow -Wimplicit-fallthrough'
  }
  install_modules_dependencies(s)
end

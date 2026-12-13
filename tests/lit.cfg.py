import lit.formats
import os
config.name = 'PatchIR-Next'
config.test_format = lit.formats.ShTest(True)
config.suffixes = ['.test']
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = os.path.join(lit_config.params['build'], 'lit')
config.substitutions.append(('%runner', 'python3 "' + config.test_source_root + '/cases.py" "' + lit_config.params['build'] + '/patchir"'))
config.environment['TMPDIR'] = os.environ.get('TMPDIR', config.test_exec_root)
config.environment['PYTHONDONTWRITEBYTECODE'] = '1'
config.substitutions.append(('%paired', '"' + lit_config.params['build'] + '/paired-test"'))

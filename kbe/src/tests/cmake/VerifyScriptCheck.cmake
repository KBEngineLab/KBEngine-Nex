cmake_minimum_required(VERSION 3.24)
foreach(required IN ITEMS KBE_EXECUTABLE KBE_TEST_DIR)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "Missing ${required}")
    endif()
endforeach()

set(assets "${KBE_TEST_DIR}/assets")
file(MAKE_DIRECTORY "${KBE_TEST_DIR}")

# 检查器应使用引擎内置 Python，不受项目环境和本机 Python 配置影响。
function(check expected)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env --unset=KBE_ROOT --unset=KBE_BIN_PATH
            "KBE_RES_PATH=${assets}/invalid" "KBE_VENV_PATH=${assets}/.venv"
            "PYTHONPATH=${assets}/common" "PYTHONHOME=${assets}/invalid" "PATH="
            "${KBE_EXECUTABLE}" --check-scripts --format=json ${ARGN}
        WORKING_DIRECTORY "${KBE_TEST_DIR}"
        RESULT_VARIABLE result OUTPUT_VARIABLE json ERROR_VARIABLE stderr
        ENCODING UTF-8 TIMEOUT 20)
    if(NOT "${result}" STREQUAL "${expected}" OR NOT "${stderr}" STREQUAL "")
        message(FATAL_ERROR "${ARGN}: expected exit ${expected}, got ${result}\n${stderr}\n${json}")
    endif()
    string(JSON status GET "${json}" exitCode)
    string(JSON completed GET "${json}" completed)
    if(NOT status EQUAL expected OR (expected LESS 2 AND NOT completed) OR (expected GREATER 1 AND completed))
        message(FATAL_ERROR "Invalid check status: ${json}")
    endif()
    set(output "${json}" PARENT_SCOPE)
endfunction()

# 完整比较诊断集合，不依赖遍历顺序，也不能让一次误报抵消一次漏报。
function(check_assets directory expected_errors expected_warnings)
    if(expected_errors)
        check(1 "--assets=${directory}")
    else()
        check(0 "--assets=${directory}")
    endif()
    file(REAL_PATH "${directory}" root)
    string(JSON scope GET "${output}" scope assets)
    string(JSON errors GET "${output}" summary errors)
    string(JSON warnings GET "${output}" summary warnings)
    string(JSON count LENGTH "${output}" diagnostics)
    set(actual "")
    while(count GREATER 0)
        math(EXPR count "${count} - 1")
        string(JSON item GET "${output}" diagnostics ${count})
        string(JSON path GET "${item}" file)
        string(JSON line GET "${item}" line)
        string(JSON code GET "${item}" code)
        list(APPEND actual "${path}:${line}:${code}")
    endwhile()
    set(expected ${ARGN})
    list(SORT actual)
    list(SORT expected)
    if(NOT scope STREQUAL root OR NOT errors EQUAL expected_errors OR NOT warnings EQUAL expected_warnings
            OR NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${directory}: expected ${expected}, got ${actual}\n${output}")
    endif()
    set(output "${output}" PARENT_SCOPE)
endfunction()

check(2)
string(JSON message GET "${output}" diagnostics 0 message)
if(NOT message STREQUAL "Missing required option --assets=<directory>.")
    message(FATAL_ERROR "Unexpected command line diagnostic: ${output}")
endif()
check(2 --assets=)
check(2 --assets=invalid)
foreach(option IN ITEMS --entity=Avatar --app=baseapp --warnings-as-errors --assets=. --version
        --check-scripts=1 --clientsdk=cxx --format=text --unsupported)
    check(2 "--assets=${assets}" "${option}")
    string(JSON code GET "${output}" diagnostics 0 code)
    if(NOT code STREQUAL "KBE9001")
        message(FATAL_ERROR "Expected an option error for ${option}: ${output}")
    endif()
endforeach()

# 同一个合法工程覆盖插件、继承、组件、关键字参数和 Cell 暴露方法的 callerID。
file(WRITE "${assets}/entities.xml" "<root><Avatar hasBase='true' hasCell='true'/></root>")
file(WRITE "${assets}/entity_defs/types.xml" [=[
<root>
  <LEVEL>UINT8</LEVEL>
  <ITEM>FIXED_DICT<Properties><id><Type>UINT64</Type></id></Properties></ITEM>
  <ITEMS>ARRAY<of>ITEM</of></ITEMS>
  <CUSTOM>FIXED_DICT<implementedBy>must_not_import.instance</implementedBy><Properties/></CUSTOM>
</root>
]=])
file(WRITE "${assets}/entity_defs/Avatar.def" [=[
<root>
  <Interfaces><Interface>State</Interface></Interfaces>
  <Components><bag><Type>Inventory</Type></bag></Components>
  <Properties><level><Type>LEVEL</Type><Flags>BASE</Flags><Default>1/0</Default></level></Properties>
  <ClientMethods><result><Arg>LEVEL</Arg><Arg>ITEMS</Arg></result></ClientMethods>
  <CellMethods><jump><Exposed/><Arg>UINT8</Arg></jump></CellMethods>
</root>
]=])
file(WRITE "${assets}/entity_defs/interfaces/State.def"
    "<root><BaseMethods><accept><Arg>INT32</Arg></accept></BaseMethods></root>")
file(WRITE "${assets}/entity_defs/components/Inventory.def" "<root><BaseMethods><store/></BaseMethods></root>")
file(WRITE "${assets}/base/components/Inventory.py" [=[
import KBEngine
class Inventory(KBEngine.EntityComponent):
    def store(self): self.owner.client.result(1, [])
]=])
file(WRITE "${assets}/plugins.xml" "<root><plugin>Off</plugin><Bag/></root>")
file(WRITE "${assets}/plugins/Off/plugin.json" [=[{"name":"Off","prefix":"Off","enabled":false}]=])
file(WRITE "${assets}/plugins/Bag/plugin.json" [=[
{"name":"Bag","prefix":"Bag","entities":[{"name":"BagManager","hasBase":true,"def":"entity_defs/BagManager.def"}],
 "components":{"base":{"entry":"plugin_entry","scriptPaths":["base"]}}}
]=])
file(WRITE "${assets}/plugins/Bag/entity_defs/BagManager.def" "<root/>")
file(WRITE "${assets}/plugins/Bag/base/BagManager.py" "from KBEngine import Entity\nclass BagManager(Entity): pass\n")
foreach(file IN ITEMS plugins/Off/base/bad.py .venv/bad.py res/bad.py client/bad.py entity_defs/bad.py)
    file(WRITE "${assets}/${file}" "return 1\n")
endforeach()
foreach(file IN ITEMS common/ast.py common/sitecustomize.py common/must_not_import.py plugins/Bag/base/plugin_entry.py)
    file(WRITE "${assets}/${file}" "open('executed', 'w').close()\nraise RuntimeError()\n")
endforeach()
file(WRITE "${assets}/.venv/inject.pth" "import sitecustomize\n")
file(WRITE "${assets}/base/Avatar.py" [=[
import KBEngine as K
from KBEngine import createEntityLocally as create
class Parent(K.Proxy):
    def accept(self, number): pass
class Avatar(Parent):
    def run(self, value, *args, **kwargs):
        self.client.result(255, [{"id": 18446744073709551615}])
        self.cell.jump(1)
        self.addTimer(1, userArg=42, repeatOffset=2)
        self.writeToDB(dbInterfaceName="primary")
        self.destroy(writeToDB=False)
        create(params={}, entityType="BagManager")
        self.level = 42
        self.addTimer(*args, **kwargs)
        self.client.result(value, [])
        if hasattr(self.client, "optionalUpdate"):
            self.client.optionalUpdate(7)
        self.businessMethod()
    def onTimer(self, tid, userArg): pass
    def shadow(self, K): K.addTimer(1)
K.projectExtension(1, option=True)
K.kbassert(True, "ok")
]=])
file(WRITE "${assets}/cell/Avatar.py" [=[
import KBEngine
class Avatar(KBEngine.Entity):
    def jump(self, callerID, strength):
        self.base.bag.store()
        self.moveToPoint((0, 1, 2), 1, 0, None, 0, 0)
        KBEngine.raycast(dst=(1, 1, 1), src=(0, 0, 0), spaceID=1)
]=])
file(WRITE "${assets}/bots/kbemain.py" [=[
import KBEngine
from Math import Vector3 as V
KBEngine.callback(1, lambda: None)
KBEngine.addBots(2, reqCreateAndLoginTickTime=1, reqCreateAndLoginTickCount=2)
V(y=1, x=2, z=3).distTo(V())
]=])
file(WRITE "${assets}/login/kbemain.py" "import KBEngine\ndef tick(timer): pass\nKBEngine.addTimer(1, 0, tick)\n")
check_assets("${assets}" 0 0)
string(JSON files GET "${output}" summary files)
string(JSON calls GET "${output}" summary checkedCalls)
if(NOT files EQUAL 10 OR calls LESS 10)
    message(FATAL_ERROR "Unexpected script or API coverage: ${output}")
endif()
foreach(reason IN ITEMS expandedArguments unknownApi unknownSignature optionalMember dynamicValue)
    string(JSON skipped GET "${output}" coverage skippedReasons "${reason}")
    if(NOT skipped)
        message(FATAL_ERROR "Missing conservative handling of ${reason}: ${output}")
    endif()
endforeach()
file(GLOB_RECURSE caches "${assets}/*.pyc")
if(EXISTS "${KBE_TEST_DIR}/executed" OR caches)
    message(FATAL_ERROR "Checking assets must not run scripts or create bytecode")
endif()

# RPC 参数错误应关联到声明该方法的 DEF。
file(APPEND "${assets}/cell/Avatar.py" "        self.client.result(300, [])\n")
check_assets("${assets}" 1 0 cell/Avatar.py:7:KBE4003)
string(JSON source GET "${output}" diagnostics 0 related 0 file)
if(NOT source STREQUAL "entity_defs/Avatar.def")
    message(FATAL_ERROR "Unexpected related DEF: ${output}")
endif()

file(WRITE "${assets}/base/Avatar.py" [=[
import KBEngine as K
class Avatar(K.Proxy):
    def accept(self): pass
    def onTimer(self, tid): pass
    def run(self):
        cell = self.cell
        self.addTimer(1)
        self.addTimer(1, initialOffset=0, repeatOffset=2, userArg=3)
        self.addTimer(1, repeatOffset=2, userArg="bad")
        self.moveToPoint()
        self.id = 12
        self.level = -1
        self.client.unknown(1)
        self.client.result(0, [{"id": 18446744073709551616}])
        self.cell.jump()
        self.cell.cell.jump(1)
        K.createEntityLocally("Missing")
        K.createEntityAnywhere(params=[], entityType="Avatar")
]=])
file(WRITE "${assets}/cell/Avatar.py" "import KBEngine\nclass Avatar(KBEngine.Entity): pass\n")
file(WRITE "${assets}/bots/kbemain.py" [=[
import KBEngine, Math
KBEngine.callback(1, lambda timer: None)
Math.Vector3(1, 2)
Math.Vector3(x=1, y=2, wrong=3)
]=])
file(WRITE "${assets}/login/kbemain.py" "import KBEngine\ndef tick(): pass\nKBEngine.addTimer(1, 0, tick)\n")
check_assets("${assets}" 20 0
    base/Avatar.py:3:KBE3105 base/Avatar.py:4:KBE3106 base/Avatar.py:6:KBE1007
    base/Avatar.py:7:KBE2002 base/Avatar.py:8:KBE2003 base/Avatar.py:9:KBE2004
    base/Avatar.py:10:KBE2001 base/Avatar.py:11:KBE2006 base/Avatar.py:12:KBE3107
    base/Avatar.py:13:KBE4001 base/Avatar.py:14:KBE4003 base/Avatar.py:15:KBE4002
    base/Avatar.py:16:KBE4004 base/Avatar.py:17:KBE2004 base/Avatar.py:18:KBE3108
    cell/Avatar.py:2:KBE3104 bots/kbemain.py:2:KBE2004 bots/kbemain.py:3:KBE2002
    bots/kbemain.py:4:KBE2003 login/kbemain.py:3:KBE2004)

# 自定义公共目录不属于某个 App；动态导出、可选导入和普通类的同名变量不应误报。
set(python "${KBE_TEST_DIR}/python-rules")
file(WRITE "${python}/entities.xml" "<root/>")
file(WRITE "${python}/gameplay/base/Shared.py" "import KBEngine\nKBEngine.getSpaceLayout()\n")
file(WRITE "${python}/common/Rules.py" "def choose(value, /, *, flag=True): return value\n")
file(WRITE "${python}/common/Dynamic.py" "def __getattr__(name): return 1\n")
file(WRITE "${python}/common/Package/__init__.py" "")
file(WRITE "${python}/cell/OnlyCell.py" "")
file(WRITE "${python}/base/imports.py" [=[
import ExternalLibrary
from Dynamic import injected
try:
    from Rules import optional
except ImportError:
    optional = None
import Package.Missing
import rules
from Rules import missing
import OnlyCell
]=])
file(WRITE "${python}/base/calls.py" [=[
import KBEngine
from Rules import choose
class Ordinary:
    def run(self, cell): return choose(cell, flag=True)
def install(changes):
    vars(KBEngine).update(changes)
    return KBEngine.time(2)
def option():
    try: return optionalValue
    except NameError: return None
]=])
file(WRITE "${python}/gameplay/Unused.py" "")
set(import_warnings
    base/imports.py:7:KBE1101 base/imports.py:8:KBE1102 base/imports.py:9:KBE1103 base/imports.py:10:KBE1104)
check_assets("${python}" 0 4 ${import_warnings})
file(WRITE "${python}/gameplay/Unused.py" "return 1\n")
file(WRITE "${python}/base/calls.py" [=[
from Rules import choose
def run():
    return Math.Vector3()
def early():
    print(value)
    value = 1
choose(value=1)
]=])
check_assets("${python}" 4 4 ${import_warnings}
    gameplay/Unused.py:1:KBE1001 base/calls.py:3:KBE1004 base/calls.py:5:KBE1006 base/calls.py:7:KBE1005)
execute_process(COMMAND "${KBE_EXECUTABLE}" --check-scripts "--assets=${python}"
    RESULT_VARIABLE status OUTPUT_VARIABLE text ERROR_VARIABLE stderr ENCODING UTF-8 TIMEOUT 20)
if(NOT status EQUAL 1 OR NOT stderr STREQUAL "" OR
        NOT text MATCHES "base/calls.py:3:12: error KBE1004: Name 'Math' is not defined.*import Math")
    message(FATAL_ERROR "Unexpected text diagnostics: ${text} ${stderr}")
endif()

# 声明和实现的错误分开验证，避免无效的 DEF 遮蔽合法脚本中的错误。
set(defs "${KBE_TEST_DIR}/def-rules")
file(WRITE "${defs}/entities.xml" "<root><Avatar hasBase='true' hasCell='true'/></root>")
file(WRITE "${defs}/base/Avatar.py" "class Other: pass\n")
file(WRITE "${defs}/entity_defs/types.xml" "<root/>")
file(WRITE "${defs}/entity_defs/Avatar.def" "<root/>")
check_assets("${defs}" 2 0 entities.xml:1:KBE3101 base/Avatar.py::KBE3102)
file(WRITE "${defs}/entities.xml" "<root><Avatar/></root>")
file(WRITE "${defs}/base/Avatar.py" "import KBEngine\nclass Avatar(KBEngine.Entity): pass\n")
file(WRITE "${defs}/entity_defs/types.xml" [=[
<root>
  <UINT8>UINT32</UINT8>
  <_Internal>UINT16</_Internal>
  <Next>Later</Next>
  <Later>INT32</Later>
</root>
]=])
file(WRITE "${defs}/entity_defs/Avatar.def" [=[
<root>
  <Properties>
    <cell><Type>UINT8</Type><Flags>BASE</Flags></cell>
    <level><Type>UINT8</Type><Flags>BASE</Flags></level>
    <level><Type>UINT8</Type><Flags>BASE</Flags></level>
  </Properties>
  <ClientMethods><level><Utype>65536</Utype></level></ClientMethods>
</root>
]=])
check_assets("${defs}" 7 0
    entity_defs/types.xml:2:KBE3023 entity_defs/types.xml:3:KBE3024 entity_defs/types.xml:4:KBE3021
    entity_defs/Avatar.def:3:KBE3037 entity_defs/Avatar.def:5:KBE3035
    entity_defs/Avatar.def:7:KBE3038 entity_defs/Avatar.def:7:KBE3039)
file(WRITE "${defs}/entity_defs/types.xml" "<root/>")
file(WRITE "${defs}/entity_defs/Avatar.def" "<root><Parent>Avatar</Parent></root>")
check_assets("${defs}" 1 0 entity_defs/Avatar.def:1:KBE3032)
file(WRITE "${defs}/entity_defs/Avatar.def" "<!DOCTYPE root [<!ENTITY a 'x'>]><root/>")
check_assets("${defs}" 1 0 entity_defs/Avatar.def:1:KBE3001)
string(REPEAT "<item>" 100 deep)
file(WRITE "${defs}/entity_defs/Avatar.def" "<root>${deep}")
check(3 "--assets=${defs}")
string(JSON code GET "${output}" diagnostics 0 code)
if(NOT code STREQUAL "KBE9999" OR NOT output MATCHES "XML depth")
    message(FATAL_ERROR "Expected XML resource limit: ${output}")
endif()

# Windows 可能不允许创建符号链接。支持时确认不会沿链接编译资产库外的脚本。
set(links "${KBE_TEST_DIR}/link-boundary")
file(WRITE "${links}/entities.xml" "<root/>")
file(WRITE "${links}/base/check.py" "import pkg.entry\n")
file(WRITE "${KBE_TEST_DIR}/outside.py" "return 1\n")
file(MAKE_DIRECTORY "${links}/pkg")
if(NOT IS_SYMLINK "${links}/pkg/entry.py")
    file(CREATE_LINK "${KBE_TEST_DIR}/outside.py" "${links}/pkg/entry.py" SYMBOLIC RESULT link_result)
endif()
if(IS_SYMLINK "${links}/pkg/entry.py")
    check_assets("${links}" 1 0 pkg/entry.py::KBE3003)
else()
    message(STATUS "Skipping symbolic link check: ${link_result}")
endif()

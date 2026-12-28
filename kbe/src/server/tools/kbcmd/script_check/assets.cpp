#include "properties.h"
#include "entitydef/limited_properties.h"

#include <expat.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <memory>
#include <optional>

namespace KBEngine::ScriptCheck
{
namespace
{
using Json = nlohmann::json;
const std::map<std::string, std::string> apps = {
	{"base", "baseapp"}, {"cell", "cellapp"}, {"bots", "bots"}, {"db", "dbmgr"},
	{"login", "loginapp"}, {"interface", "interfaces"}, {"logger", "logger"}
};
const std::map<std::string, std::string> parts = {
	{"Base", "baseapp"}, {"Cell", "cellapp"}, {"Client", "bots"}
};
const std::set<std::string> builtinTypes = {
	"UINT8", "UINT16", "UINT32", "UINT64", "INT8", "INT16", "INT32", "INT64",
	"FLOAT", "DOUBLE", "STRING", "UNICODE", "BLOB", "PYTHON", "PY_DICT", "PY_LIST",
	"PY_TUPLE", "ENTITYCALL", "VECTOR2", "VECTOR3", "VECTOR4"
};

bool matchesPrefix(const std::string& name, const std::string& prefix)
{
	if (name.size() <= prefix.size() || name.compare(0, prefix.size(), prefix) != 0) return false;
	const char next = name[prefix.size()];
	return next == '_' || (next >= 'A' && next <= 'Z');
}

struct Node
{
	std::string name, text;
	Location at;
	std::map<std::string, std::string> attributes;
	std::vector<Node> children;

	const Node* find(const std::string& key) const
	{
		for (const auto& child : children)
			if (child.name == key)
				return &child;
		return nullptr;
	}

	std::string value(const std::string& key) const
	{
		auto* child = find(key);
		return child ? child->text : "";
	}
};

// 运行时的 XML 加载会进入资源管理器和脚本初始化。这里仅解析结构并记录声明位置。
struct Document
{
	std::unique_ptr<XML_ParserStruct, decltype(&XML_ParserFree)> parser{XML_ParserCreate(nullptr), XML_ParserFree};
	Node document;
	std::vector<Node*> stack{&document};
	std::exception_ptr failure;
	std::string file;
	size_t nodes = 0;

	Location location() const
	{
		return {file, static_cast<int>(XML_GetCurrentLineNumber(parser.get())),
			static_cast<int>(XML_GetCurrentColumnNumber(parser.get())) + 1};
	}

	template<class F>
	void handle(F operation) noexcept
	{
		try { operation(); }
		catch (...)
		{
			failure = std::current_exception();
			XML_StopParser(parser.get(), XML_FALSE);
		}
	}

	std::optional<Node> parse(Report& report, const fs::path& path)
	{
		if (!parser) throw std::bad_alloc();
		file = report.relative(path);
		auto* p = parser.get();
		XML_SetUserData(p, this);
		XML_SetStartDoctypeDeclHandler(p, [](void* state, const char*, const char*, const char*, int) {
			XML_StopParser(static_cast<Document*>(state)->parser.get(), XML_FALSE);
		});
		XML_SetElementHandler(p, [](void* state, const char* name, const char** attrs) {
			auto& doc = *static_cast<Document*>(state);
			doc.handle([&] {
				if (doc.stack.size() > 96 || ++doc.nodes > 200000)
					throw std::length_error("XML depth or node count limit exceeded in " + doc.file);
				auto& child = doc.stack.back()->children.emplace_back();
				child.name = name;
				child.at = doc.location();
				for (; *attrs; attrs += 2)
					child.attributes.emplace(attrs[0], attrs[1]);
				doc.stack.push_back(&child);
			});
		}, [](void* state, const char*) {
			auto& doc = *static_cast<Document*>(state);
			doc.handle([&] {
				auto& text = doc.stack.back()->text;
				text.erase(0, text.find_first_not_of(" \t\r\n"));
				text.erase(text.find_last_not_of(" \t\r\n") + 1);
				doc.stack.pop_back();
			});
		});
		XML_SetCharacterDataHandler(p, [](void* state, const char* text, int size) {
			auto& doc = *static_cast<Document*>(state);
			doc.handle([&] { doc.stack.back()->text.append(text, size); });
		});
		auto data = report.read(path);
		if (XML_Parse(p, data.data(), static_cast<int>(data.size()), XML_TRUE) != XML_STATUS_OK)
		{
			if (failure) std::rethrow_exception(failure);
			report.add(3001, location(), XML_GetErrorCode(p) == XML_ERROR_ABORTED ?
				"XML DOCTYPE declarations and external entities are not allowed." : XML_ErrorString(XML_GetErrorCode(p)));
			return {};
		}
		return std::move(document.children.front());
	}
};

bool identifier(const std::string& name)
{
	return !name.empty() && name.find_first_not_of(
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789") == std::string::npos;
}

bool inside(const fs::path& root, const fs::path& path)
{
	auto rel = fs::weakly_canonical(path).lexically_relative(root);
	return !rel.empty() && *rel.begin() != "..";
}

// 只对文件系统实际能打开的目录校正大小写。保留链接的原路径，交给扫描时的边界检查。
fs::path directorySpelling(const fs::path& path)
{
	if (!fs::is_directory(path)) return path;
	auto actual = fs::canonical(path);
	if (actual != path && foldedModulePath(actual) == foldedModulePath(path) && !fs::is_symlink(path))
		return actual;
	return path;
}

struct Registration
{
	Definition def;
	fs::path root, file;
};

class Loader
{
	Project& project;
	Report& report;
	std::vector<Registration> registrations;
	std::vector<std::pair<fs::path, std::string>> pluginRoots;
	std::set<std::pair<fs::path, std::string>> scannedRoots;
	std::set<std::string> prefixes, typeStack, validated;
	std::map<std::string, Location> typeNames;
	std::map<std::string, size_t> typeOrder;
	std::map<std::pair<std::string, std::string>, std::map<unsigned, Location>> explicitIds;
	std::map<fs::path, std::optional<Node>> documents;
	std::set<fs::path> visiting;
	std::map<std::string, fs::path> componentFiles;

	const Node* xml(const fs::path& path, const Location& from)
	{
		if (!inside(report.scripts, path) || !fs::is_regular_file(path))
		{
			report.add(3002, from, "File missing or outside the script directory: " + report.relative(path));
			return nullptr;
		}
		auto [it, added] = documents.try_emplace(path);
		if (added) it->second = Document().parse(report, path);
		return it->second ? &*it->second : nullptr;
	}

	void scan(const fs::path& dir, const std::string& app,
		const std::set<fs::path>& separate = {}, size_t depth = 0)
	{
		if (separate.count(dir) || !fs::is_directory(dir)) return;
		// 实体、入口和 scriptPaths 可能重复声明同一目录。跨端扫描仍需合并可见性。
		if (!depth && separate.empty() && !scannedRoots.emplace(dir, app).second) return;
		if (depth > 64) throw std::length_error("Directory depth limit exceeded at " + report.relative(dir));
		if (!inside(report.scripts, dir) || fs::canonical(dir) != dir)
		{
			report.add(3003, {report.relative(dir)}, "Directory path contains a link or is outside the script directory.");
			return;
		}
		static const std::set<std::string> ignored = {
			"venv", "__pycache__", "logs", "tests", "build", "dist", "node_modules"
		};
		for (const auto& entry : fs::directory_iterator(dir))
		{
			const auto& path = entry.path();
			const auto name = path.filename().u8string();
			if (name.front() == '.' || ignored.count(name)) continue;
			if (entry.is_directory())
			{
				scan(path, app, separate, depth + 1);
				continue;
			}
			const bool bytecode = path.extension() == ".pyc";
			if ((!bytecode && path.extension() != ".py") || !entry.is_regular_file()) continue;
			// 引擎允许并列分发 .pyc。源码优先，__pycache__ 下的缓存不算独立实现。
			if (bytecode && fs::is_regular_file(fs::path(path).replace_extension(".py"))) continue;
			if (entry.is_symlink() || !inside(report.scripts, path))
			{
				report.add(3003, {report.relative(path)}, "Links to other scripts are not allowed.");
				continue;
			}
			auto [it, added] = project.modules.try_emplace(path);
			auto& module = it->second;
			module.file = report.relative(path);
			module.app = added || module.app == app ? app : "common";
			if (bytecode) module.bytecodeOnly = module.dynamic = true;
			if (app != "common") project.enabledApps.insert(app);
		}
	}

	void sharedScripts(const fs::path& root, std::set<fs::path> separate = {})
	{
		// 脚本根目录在 sys.path 上，自定义包也能以 plugins.<插件名>.<包名> 的形式导入。
		// 只排除具体路径，不能把公共包内名为 base、cell 等的子目录当成端目录。
		for (const auto& item : apps) separate.insert(directorySpelling(root / item.first));
		for (auto folder : {"client", "entity_defs", "res"}) separate.insert(directorySpelling(root / folder));
		if (root == report.scripts)
		{
			separate.insert(directorySpelling(root / "plugins"));
			separate.insert(directorySpelling(root / "scripts"));
		}
		scan(root, "common", separate);
	}

	void scripts(const fs::path& root, const std::string& folder, bool plugin)
	{
		auto dir = directorySpelling(root / folder);
		const auto& app = apps.at(folder);
		auto& paths = project.searchPaths[app];
		if (!plugin)
		{
			for (auto shared : {"common", "data", "user_type"}) paths.push_back(directorySpelling(root / shared));
			if (app == "bots") paths.push_back(root);
			else
			{
				paths.insert(paths.begin(), root);
				paths.push_back(directorySpelling(root / "server_common"));
			}
		}
		paths.push_back(dir);
		if (!plugin && (folder == "base" || folder == "cell" || folder == "bots"))
		{
			paths.push_back(directorySpelling(dir / "interfaces"));
			paths.push_back(directorySpelling(dir / "components"));
		}
		scan(dir, app);
	}

	fs::path pluginPath(const fs::path& root, std::string name)
	{
		std::replace(name.begin(), name.end(), '\\', '/');
		const auto relative = fs::u8path(name);
		if (name.empty() || name.find(':') != std::string::npos || name.find('\0') != std::string::npos ||
			relative.has_root_path() || std::find(relative.begin(), relative.end(), "..") != relative.end() ||
			!inside(root, root / relative))
			throw std::invalid_argument("Invalid path or path outside the plugin directory: " + name);
		return (root / relative).lexically_normal();
	}

	void pluginEntry(const fs::path& root, const std::string& name, const std::string& folder, std::string entry)
	{
		if (entry.empty()) return;
		pluginPath(root, entry);
		if (folder == "client") return;
		// 与 PluginRuntime::buildModuleName 一致，短名相对当前端，完整包名可能指定另一个端目录。
		if (entry.size() > 3 && entry.compare(entry.size() - 3, 3, ".py") == 0) entry.resize(entry.size() - 3);
		std::replace(entry.begin(), entry.end(), '/', '.');
		std::replace(entry.begin(), entry.end(), '\\', '.');
		auto dir = folder;
		if (entry.rfind("plugins.", 0) == 0)
		{
			const auto package = "plugins." + name + ".";
			if (entry.rfind(package, 0) != 0) return;
			dir = entry.substr(package.size(), entry.find('.', package.size()) - package.size());
		}
		// 自定义公共包由 sharedScripts 扫描，入口本身不向 sys.path 添加目录。
		if (apps.count(dir)) scan(directorySpelling(root / dir), apps.at(folder));
	}

	void plugin(const std::string& name, const Location& from)
	{
		auto root = directorySpelling(report.scripts / "plugins" / name);
		auto path = root / "plugin.json";
		if (!inside(report.scripts, root) || !inside(root, path) || !fs::is_regular_file(path))
		{
			report.add(3010, from, "Missing or invalid plugin.json for '" + name + "'.");
			return;
		}
		Location at{report.relative(path)};
		try
		{
			auto data = Json::parse(report.read(path));
			auto prefix = data.at("prefix").get<std::string>();
			if (data.at("name") != name || !identifier(prefix))
				throw std::invalid_argument("Invalid plugin name or prefix for '" + name + "'.");
			if (!data.value("enabled", true)) return;
			if (!prefixes.insert(prefix).second) throw std::invalid_argument("Duplicate plugin prefix '" + prefix + "'.");
			pluginRoots.emplace_back(root, prefix);
			// 插件的 common 始终对所有端可见，即使某个端又单独声明了它或它的子目录。
			auto common = directorySpelling(root / "common");
			std::set<fs::path> separate{common};
			scan(common, "common");
			for (const auto& pair : apps)
				project.searchPaths[pair.second].push_back(common);
			std::set<std::string> folders{"bots"};
			auto entities = data.value("entities", Json::array());
			if (!entities.is_array()) throw std::invalid_argument("'entities' must be an array.");
			for (const auto& entity : entities)
			{
				Definition def{entity.at("name").get<std::string>(), at};
				if (!identifier(def.name) || !matchesPrefix(def.name, prefix))
					throw std::invalid_argument("Entity '" + def.name + "' does not match the plugin prefix.");
				for (const auto& [part, app] : parts)
				{
					if (!entity.value("has" + part, false)) continue;
					def.required.insert(app);
					if (part != "Client") folders.insert(part == "Base" ? "base" : "cell");
				}
				registrations.push_back({std::move(def), root, pluginPath(root, entity.at("def"))});
			}
			for (const auto& folder : folders) scripts(root, folder, true);
			auto components = data.value("components", Json::object());
			if (!components.is_object()) throw std::invalid_argument("'components' must be an object.");
			for (const auto& [folder, config] : components.items())
			{
				if ((!apps.count(folder) && folder != "client") || !config.is_object())
					throw std::invalid_argument("Invalid plugin component '" + folder + "'.");
				pluginEntry(root, name, folder, config.value("entry", ""));
				auto paths = config.value("scriptPaths", Json::array());
				if (!paths.is_array()) throw std::invalid_argument("'scriptPaths' must be an array.");
				for (const auto& item : paths)
				{
					auto dir = pluginPath(root, item);
					// 目录枚举返回的路径不带末尾分隔符，清单中的 "pkg/" 应与 "pkg" 指向同一目录。
					if (!dir.has_filename()) dir = dir.parent_path();
					dir = directorySpelling(dir);
					separate.insert(dir);
					if (folder == "client") continue;
					const auto& app = apps.at(folder);
					if (!fs::is_directory(dir)) report.add(3010, at, "Plugin script directory does not exist: " + report.relative(dir));
					auto& search = project.searchPaths[app];
					if (std::find(search.begin(), search.end(), dir) == search.end()) search.push_back(dir);
					scan(dir, app);
				}
			}
			sharedScripts(root, std::move(separate));
		}
		catch (const Json::exception&) { report.add(3010, at, "Invalid JSON, field or value type for plugin '" + name + "'."); }
		catch (const std::invalid_argument& e) { report.add(3010, at, e.what()); }
	}

	DataType type(const Node& node)
	{
		DataType result{node.text, node.at};
		if (node.text == "ARRAY")
		{
			if (auto* of = node.find("of")) result.fields["of"] = type(*of);
			else report.add(3020, node.at, "ARRAY requires an 'of' element.");
		}
		if (node.text == "FIXED_DICT")
		{
			result.custom = node.find("implementedBy") != nullptr;
			auto* fields = node.find("Properties");
			if (!fields) report.add(3020, node.at, "FIXED_DICT requires a 'Properties' element.");
			else for (const auto& field : fields->children)
			{
				if (!field.find("Type") || !result.fields.emplace(field.name, type(*field.find("Type"))).second)
					report.add(3020, field.at, "Duplicate dictionary field or missing Type for '" + field.name + "'.");
			}
		}
		return result;
	}

	void validate(const DataType& data, std::optional<size_t> before = {})
	{
		if (builtinTypes.count(data.name) || data.name == "ARRAY" || data.name == "FIXED_DICT")
		{
			for (const auto& field : data.fields) validate(field.second, before);
			return;
		}
		// 注册按文件和 XML 声明顺序进行。即使目标已由其他引用验证，也不能向前引用。
		auto order = typeOrder.find(data.name);
		if (before && order != typeOrder.end() && order->second > *before)
			report.add(3021, data.at, "Data type '" + data.name + "' is referenced before its declaration.",
				{}, project.types.at(data.name).at);
		if (validated.count(data.name)) return;
		if (typeStack.size() > 64) throw std::length_error("Data type nesting limit exceeded in " + data.at.file);
		auto it = project.types.find(data.name);
		if (it == project.types.end()) report.add(3021, data.at, "Unknown data type '" + data.name + "'.");
		else if (!typeStack.insert(data.name).second) report.add(3022, data.at, "Circular type reference to '" + data.name + "'.");
		else
		{
			validate(it->second, order->second);
			typeStack.erase(data.name);
			validated.insert(data.name);
		}
	}

	void types(const fs::path& root, const std::string& prefix = {})
	{
		auto path = root / "entity_defs/types.xml";
		if (!fs::exists(path)) return;
		if (auto* document = xml(path, {report.relative(path)}))
			for (const auto& alias : document->children)
			{
				// 引擎仅在注册时忽略大小写，引用仍需保留声明中的原始拼写。
				auto key = alias.name;
				std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::toupper(c); });
				auto [previous, added] = typeNames.emplace(key, alias.at);
				if (!added || builtinTypes.count(key))
				{
					report.add(3023, alias.at, "Duplicate or built-in type '" + alias.name + "'.", {},
						added ? Location{} : previous->second);
					continue;
				}
				if (alias.name.front() == '_')
					report.add(3024, alias.at, "Type name '" + alias.name + "' cannot start with '_'.");
				else if (!prefix.empty() && !matchesPrefix(alias.name, prefix))
					report.add(3024, alias.at, "Type '" + alias.name + "' does not match plugin prefix '" + prefix + "'.");
				typeOrder.emplace(alias.name, typeOrder.size());
				project.types.emplace(alias.name, type(alias));
			}
	}

	// 属性与组件共享编号，RPC 按所属端独立编号。自动分配的编号依赖引擎加载顺序，不推算。
	void checkId(const Definition& def, const Node& node, const std::string& app = {}, bool component = false)
	{
		auto* id = node.find("Utype");
		if (!id || id->text.empty()) return;
		const auto* start = id->text.data();
		const auto* end = start + id->text.size();
		if (*start == '+') ++start;
		int value = 0;
		auto parsed = std::from_chars(start, end, value);
		if (parsed.ptr != end || parsed.ec == std::errc::invalid_argument) return;
		if (component && id->text.front() == '-') return;
		if (parsed.ec != std::errc{} || value < 0 || value > 65535)
		{
			report.add(3039, id->at, "Utype for '" + node.name + "' is outside the UINT16 range.", app);
			return;
		}
		if (!value && (!app.empty() || component)) return;
		auto [previous, added] = explicitIds[{def.name, app}].emplace(value, id->at);
		if (!added)
			report.add(3039, id->at, "Duplicate Utype " + std::to_string(value) + " in '" + def.name + "'.",
				app, previous->second);
	}

	void checkName(const Definition& def, const Node& node, bool method = false)
	{
		if (!method)
			for (const auto& reserved : ENTITY_LIMITED_PROPERTYS)
				if (node.name == reserved)
				{
					report.add(3037, node.at, "Reserved engine property name '" + node.name + "'.");
					return;
				}
		// 接口和父类可能先声明任意一种成员，冲突与遍历次序无关。
		if (def.components.count(node.name) || (method && def.properties.count(node.name)) ||
			(!method && std::any_of(def.methods.begin(), def.methods.end(),
				[&](const auto& group) { return group.second.count(node.name); })))
			report.add(3038, node.at, "Conflicting DEF member '" + def.name + "." + node.name + "'.");
	}

	void component(Definition& def, const Node& node, const fs::path& root)
	{
		auto name = node.value("Type");
		if (name.empty()) name = node.value("type");
		if (!identifier(name) || def.components.count(node.name))
		{
			report.add(3030, node.at, "Duplicate component or invalid type for '" + node.name + "'.");
			return;
		}
		checkName(def, node);
		if (def.properties.count(node.name))
			report.add(3038, node.at, "Conflicting DEF member '" + def.name + "." + node.name + "'.");
		checkId(def, node, {}, true);
		def.components.emplace(node.name, name);
		// 与 EntityDef::loadComponents 一致，组件相对所属实体的定义目录解析。
		const auto path = root / "components" / (name + ".def");
		auto [it, added] = project.definitions.try_emplace(name);
		auto& target = it->second;
		if (added)
		{
			target = Definition{name, node.at, true};
			componentFiles[name] = path;
			std::set<fs::path> loaded;
			loadDef(target, path, path.parent_path(), loaded, node.at);
		}
		else if (!target.component || componentFiles[name] != path || visiting.count(path))
			report.add(3031, node.at, "Conflicting or circular component reference to '" + name + "'.");
		target.owners.insert(def.name);
	}

	void loadDef(Definition& def, const fs::path& path, const fs::path& root,
		std::set<fs::path>& loaded, const Location& from)
	{
		if (visiting.size() >= 64) throw std::length_error("DEF nesting limit exceeded in " + from.file);
		if (visiting.count(path))
		{
			report.add(3032, from, "Circular DEF reference to " + report.relative(path));
			def.valid = false;
			return;
		}
		if (!loaded.insert(path).second) return;
		const auto* doc = xml(path, from);
		if (!doc) { def.valid = false; return; }
		visiting.insert(path);
		auto include = [&](const Node& ref, const fs::path& dir) {
			if (!identifier(ref.text))
			{
				report.add(3033, ref.at, "Invalid DEF reference '" + ref.text + "'.");
				def.valid = false;
			}
			else loadDef(def, dir / (ref.text + ".def"), root, loaded, ref.at);
		};
		if (auto* parent = doc->find("Parent")) include(*parent, root);
		if (auto* interfaces = doc->find("Interfaces"))
			for (const auto& item : interfaces->children) include(item, root / "interfaces");
		if (auto* components = doc->find("Components"))
			for (const auto& item : components->children) component(def, item, root);
		if (auto* properties = doc->find("Properties"))
			for (const auto& item : properties->children)
			{
				static const std::set<std::string> flags = {"BASE", "BASE_AND_CLIENT", "CELL_PRIVATE",
					"CELL_PUBLIC", "ALL_CLIENTS", "CELL_PUBLIC_AND_OWN", "OTHER_CLIENTS", "OWN_CLIENT"};
				auto* field = item.find("Type");
				auto flag = item.value("Flags");
				std::transform(flag.begin(), flag.end(), flag.begin(), [](unsigned char c) { return std::toupper(c); });
				if (!field || !flags.count(flag))
				{
					report.add(3034, item.at, "Missing Type or invalid Flags for property '" + item.name + "'.");
					continue;
				}
				Property property{type(*field), flag};
				validate(property.type);
				checkName(def, item);
				checkId(def, item);
				const Property* duplicate = nullptr;
				for (const auto& [part, app] : parts)
				{
					if (!visible(app, property)) continue;
					if (def.component) def.required.insert(app);
					if ((duplicate = findProperty(def, app, item.name))) break;
				}
				if (duplicate)
					report.add(3035, item.at, "Duplicate property '" + item.name + "'.", {}, duplicate->type.at);
				else def.properties.emplace(item.name, std::move(property));
			}
		for (const auto& [part, app] : parts)
		{
			auto* methods = doc->find(part + "Methods");
			if (!methods) continue;
			for (const auto& item : methods->children)
			{
				checkName(def, item, true);
				checkId(def, item, app);
				if (def.component) def.required.insert(app);
				Method method{item.at};
				// EntityDef::loadDefClientMethods 不读取 Exposed，也不注入 callerID。
				method.exposed = part != "Client" && item.find("Exposed") != nullptr;
				if (method.exposed) method.caller = Method::Caller::Unknown;
				for (const auto& arg : item.children)
					if (arg.name == "Arg")
					{
						method.args.push_back(type(arg));
						validate(method.args.back());
					}
				if (!def.methods[app].emplace(item.name, std::move(method)).second)
					report.add(3036, item.at, "Duplicate method '" + item.name + "'.", app);
			}
		}
		visiting.erase(path);
	}

public:
	explicit Loader(Project& p) : project(p), report(p.report) {}

	void load()
	{
		if (!fs::is_directory(report.assets))
		{
			report.add(9002, {}, "Asset directory does not exist: " + report.assets.generic_u8string());
			return;
		}
		report.assets = fs::canonical(report.assets);
		bool direct = fs::is_regular_file(report.assets / "entities.xml");
		bool nested = fs::is_regular_file(report.assets / "scripts/entities.xml");
		if (direct == nested)
		{
			report.add(9002, {}, direct ? "Ambiguous asset directory: both entities.xml and scripts/entities.xml exist." :
				"Cannot find entities.xml or scripts/entities.xml in the asset directory.");
			return;
		}
		report.scripts = direct ? report.assets : directorySpelling(report.assets / "scripts");
		if (fs::canonical(report.scripts) != report.scripts)
		{
			report.add(9002, {}, "The scripts directory must not link to another directory.");
			return;
		}
		const auto& root = report.scripts;
		sharedScripts(root);
		for (const auto& item : apps) scripts(root, item.first, false);
		if (fs::exists(root / "plugins.xml"))
		{
			std::set<std::string> seen;
			if (auto* plugins = xml(root / "plugins.xml", {"plugins.xml"}))
				for (const auto& node : plugins->children)
				{
					auto name = node.name != "plugin" ? node.name :
						node.attributes.count("name") ? node.attributes.at("name") : node.text;
					if (!identifier(name) || !seen.insert(name).second)
						report.add(3010, node.at, "Duplicate or invalid plugin name '" + name + "'.");
					else plugin(name, node.at);
				}
		}
		for (const auto& [pluginRoot, prefix] : pluginRoots) types(pluginRoot, prefix);
		types(root);
		for (const auto& item : project.types) validate(item.second, typeOrder.at(item.first));
		if (auto* entities = xml(root / "entities.xml", {report.relative(root / "entities.xml")}))
			for (const auto& node : entities->children)
			{
				Definition def{node.name, node.at};
				for (const auto& [part, app] : parts)
				{
					auto flag = node.attributes.find("has" + part);
					if (flag == node.attributes.end()) continue;
					auto value = flag->second;
					std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return std::tolower(c); });
					(value == "true" ? def.required : def.disabled).insert(app);
				}
				registrations.push_back({std::move(def), root, root / "entity_defs" / fs::u8path(node.name + ".def")});
			}
		for (auto& reg : registrations)
		{
			auto [it, added] = project.definitions.emplace(reg.def.name, reg.def);
			if (!added)
			{
				report.add(3004, reg.def.at, "Duplicate entity '" + reg.def.name + "'.", {}, it->second.at);
				continue;
			}
			std::set<fs::path> loaded;
			loadDef(it->second, reg.file, reg.root / "entity_defs", loaded, reg.def.at);
		}
	}
};
}

void loadAssets(Project& project)
{
	Loader(project).load();
}
}

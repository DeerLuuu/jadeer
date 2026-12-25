'use strict';

// Jadeer pre-LSP toolkit: the single source of truth for language data.
// Everything in this file is plain data so the rest of the core (and later an
// LSP server) can consume it without touching vscode.
//
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.1.

/** All Jadeer keywords (control / exception / declaration / word operators / constants). */
const KEYWORDS = [
  'if', 'elif', 'else', 'for', 'while', 'break', 'continue',
  'return', 'pass', 'match', 'case', 'with',
  'try', 'except', 'finally', 'raise',
  'var', 'func', 'class', 'extends', 'uses', 'signal', 'const',
  'static', 'enum', 'trait', 'abstract', 'interface', 'implements',
  'import', 'from', 'as',
  'and', 'or', 'not', 'in', 'is', 'await', 'async', 'out',
  'true', 'false', 'null', 'self', 'super'
];

/** The 19 predefined exception classes. */
const EXCEPTIONS = [
  'BaseException', 'Exception', 'ValueError', 'TypeError', 'KeyError',
  'IndexError', 'RuntimeError', 'StopIteration', 'ZeroDivisionError',
  'FileNotFoundError', 'OSError', 'TimeoutError', 'ConnectionError',
  'PermissionError', 'NotImplementedError', 'AssertionError',
  'AttributeError', 'NameError', 'EOFError'
];

// Implemented types only. Deliberately excludes Object/LLM/Tensor and the
// unimplemented math/LLM pseudo-types (Vector, Transform, Color, ...).
const BASE_TYPES = [
  'int', 'float', 'bool', 'String', 'void', 'any', 'Array',
  'Dictionary', 'Tuple', 'Set', 'Range', 'Callable', 'Task'
];

// `std.async.CancelledError` is a type, but only reachable through the
// std.async namespace. It is kept qualified in TYPES so it never leaks into
// top-level completion.
const TYPES = BASE_TYPES.concat(EXCEPTIONS, ['std.async.CancelledError']);

/** Builtin functions. ApiEntry: { name, namespace, signature, insert, doc }. */
const BUILTIN_FUNCTIONS = [
  {
    name: 'print',
    namespace: 'builtin',
    signature: 'print(...)',
    insert: 'print(${1:value})',
    doc: '内建函数：把参数按单值格式化规则打印到标准输出并换行。'
  },
  {
    name: 'len',
    namespace: 'builtin',
    signature: 'len(x)',
    insert: 'len(${1:value})',
    doc: '内建函数：返回 Array/Tuple/Dictionary/Set/String/Range 的长度。'
  },
  {
    name: 'assert',
    namespace: 'builtin',
    signature: 'assert(cond, msg?)',
    insert: 'assert(${1:condition}, ${2:message})',
    doc: '内建函数：条件为假时抛出 AssertionError；可选的 msg 作为错误消息。'
  },
  {
    name: 'range',
    namespace: 'builtin',
    signature: 'range(start, stop?, step?)',
    insert: 'range(${1:stop})',
    doc: '内建函数：产生整数 Range。支持 `range(stop)`、`range(start, stop)`、`range(start, stop, step)`；step 为 0 会报错。'
  },
  {
    name: 'prompt',
    namespace: 'builtin',
    signature: 'prompt(template)',
    insert: 'prompt("${1:template}")',
    doc: '上下文关键字（模板调用）：`prompt("Hello {name}")` 返回 String。参数必须恰好是一个字符串字面量，`{expr}` 按当前作用域求值，`{{` / `}}` 为字面量花括号。'
  }
];

const STD_NAMESPACES = { std: ['fs', 'env', 'async', 'text', 'num', 'bytes'] };

/** Standard-library members keyed by full namespace. ApiEntry[] per namespace. */
const STD_APIS = {
  'std.fs': [
    {
      name: 'read_text',
      namespace: 'std.fs',
      signature: 'read_text(path: String) -> String',
      insert: 'read_text(${1:path})',
      doc: '读取 UTF-8 文本文件并返回其内容。I/O 失败抛出 OSError 家族异常。'
    },
    {
      name: 'write_text',
      namespace: 'std.fs',
      signature: 'write_text(path: String, text: String) -> void',
      insert: 'write_text(${1:path}, ${2:text})',
      doc: '以 UTF-8 覆盖写入文本文件（不自动创建父目录）。I/O 失败抛出 OSError 家族异常。'
    },
    {
      name: 'read_bytes',
      namespace: 'std.fs',
      signature: 'read_bytes(path: String) -> Array[int]',
      insert: 'read_bytes(${1:path})',
      doc: '读取文件原始字节并返回 0..255 的 Array[int]；适用于二进制协议、序列化与自举 .jbc 文件。'
    },
    {
      name: 'write_bytes',
      namespace: 'std.fs',
      signature: 'write_bytes(path: String, bytes: Array[int]) -> void',
      insert: 'write_bytes(${1:path}, ${2:bytes})',
      doc: '覆盖写入原始字节数组（每个元素必须在 0..255）；用于二进制文件与 .jbc 镜像写出。'
    }
  ],
  'std.env': [
    {
      name: 'args',
      namespace: 'std.env',
      signature: 'args() -> Array[String]',
      insert: 'args()',
      doc: '返回 CLI `--` 之后的参数；每次调用返回一个新的 Array[String]。'
    }
  ],
  'std.async': [
    {
      name: 'spawn',
      namespace: 'std.async',
      signature: 'spawn[T](task) -> Task[T]',
      insert: 'spawn[${1:T}](${2:task})',
      doc: '把已经通过 Task[T] 调用表达式创建的任务交给事件循环后台执行；类型实参必须显式给出，例如 `std.async.spawn[int](worker())`。'
    },
    {
      name: 'CancelledError',
      namespace: 'std.async',
      signature: 'CancelledError',
      insert: 'CancelledError',
      doc: '`std.async.CancelledError`：直接继承 BaseException（不是 Exception 子类），`except Exception` 不会捕获它。'
    }
  ],
  'std.text': [
    {
      name: 'utf8_bytes',
      namespace: 'std.text',
      signature: 'utf8_bytes(text: String) -> Array[int]',
      insert: 'utf8_bytes(${1:text})',
      doc: '把 Unicode String 编码为 UTF-8 字节数组（0..255）；不会添加 BOM，空串返回空数组。'
    }
  ],
  'std.num': [
    {
      name: 'float_bits',
      namespace: 'std.num',
      signature: 'float_bits(value: float) -> Array[int]',
      insert: 'float_bits(${1:value})',
      doc: '返回 IEEE-754 binary64 的 8 字节小端位模式，逐位保留 ±0、NaN 载荷、Inf 与次正规数。'
    }
  ],
  'std.bytes': [
    {
      name: 'concat',
      namespace: 'std.bytes',
      signature: 'concat(parts: Array[Array[int]]) -> Array[int]',
      insert: 'concat(${1:parts})',
      doc: '按顺序拼接多个字节数组，返回新的扁平 Array[int]；用于高效组装 .jbc 等二进制镜像。'
    },
    {
      name: 'fnv1a64',
      namespace: 'std.bytes',
      signature: 'fnv1a64(data: Array[int]) -> int',
      insert: 'fnv1a64(${1:data})',
      doc: '按标准 64-bit FNV-1a 算法计算字节数组的非负校验和。'
    }
  ]
};

/** Container / signal methods. MethodEntry: { name, owner, signature, insert, doc }. */
const CONTAINER_METHODS = [
  { name: 'append', owner: 'Array', signature: 'append(v)', insert: 'append(${1:value})', doc: '向 Array 追加一个元素。' },
  { name: 'pop', owner: 'Array', signature: 'pop() -> T', insert: 'pop()', doc: '移除并返回 Array 的最后一个元素；空数组在运行期报错。' },
  { name: 'get', owner: 'Dictionary', signature: 'get(k, default) -> V', insert: 'get(${1:key}, ${2:default})', doc: '读取 Dictionary 的值；键缺失时返回 default。' },
  { name: 'keys', owner: 'Dictionary', signature: 'keys() -> Array[K]', insert: 'keys()', doc: '返回 Dictionary 的全部键（插入顺序）的 Array。' },
  { name: 'values', owner: 'Dictionary', signature: 'values() -> Array[V]', insert: 'values()', doc: '返回 Dictionary 的全部值（插入顺序）的 Array。' },
  { name: 'add', owner: 'Set', signature: 'add(v)', insert: 'add(${1:value})', doc: '向 Set 添加一个元素。' },
  { name: 'remove', owner: 'Set', signature: 'remove(v) -> bool', insert: 'remove(${1:value})', doc: '从 Set 移除元素；存在并被移除时返回 true。' },
  { name: 'split', owner: 'String', signature: 'split(sep) -> Array[String]', insert: 'split(${1:sep})', doc: '按分隔符 sep 切分 String，返回 Array[String]。' },
  { name: 'trim', owner: 'String', signature: 'trim() -> String', insert: 'trim()', doc: '去除 String 首尾空白，返回新 String。' },
  { name: 'starts_with', owner: 'String', signature: 'starts_with(prefix) -> bool', insert: 'starts_with(${1:prefix})', doc: '判断 String 是否以 prefix 开头。' },
  { name: 'ends_with', owner: 'String', signature: 'ends_with(suffix) -> bool', insert: 'ends_with(${1:suffix})', doc: '判断 String 是否以 suffix 结尾。' },
  { name: 'emit', owner: 'signal', signature: 'emit(args...)', insert: 'emit(${1:args})', doc: 'signal 操作：按声明参数同步触发所有已连接处理器（协程处理器进入就绪队列）。' },
  { name: 'connect', owner: 'signal', signature: 'connect(handler)', insert: 'connect(${1:handler})', doc: 'signal 操作：连接一个 Callable 处理器；同一处理器重复连接只生效一次。' },
  { name: 'disconnect', owner: 'signal', signature: 'disconnect(handler)', insert: 'disconnect(${1:handler})', doc: 'signal 操作：移除首个匹配的连接。' },
  { name: 'is_connected', owner: 'signal', signature: 'is_connected(handler) -> bool', insert: 'is_connected(${1:handler})', doc: 'signal 操作：判断处理器当前是否已连接。' }
];

/** The only implemented annotations. `@prompt` is NOT an annotation. */
const ANNOTATIONS = ['@export', '@tool'];

const KEYWORD_DOCS = {
  if: '条件分支：`if cond:`（可接 `elif` / `else`）。',
  elif: '`if` 的补充条件分支：`elif cond:`。',
  else: '`if` / `try` / `for` / `while` 的 else 分支。',
  for: '遍历容器、Range 或 String：`for item in items:`。',
  while: '条件循环：`while cond:`。',
  break: '跳出最内层循环（`for` / `while`）。',
  continue: '跳过本次循环剩余部分，进入下一次迭代。',
  return: '从函数返回值：`return expr`；void 函数可写 `return`。',
  pass: '空语句占位，不做任何事。',
  match: '模式匹配：`match value:` 后接 `case` 分支（含枚举/序列/类模式与穷尽性检查）。',
  case: '`match` 的一个模式分支：`case Pattern:`（可带守卫）。',
  with: '上下文管理：`with expr as name:`，进入/退出时调用协议的 `_enter` / `_exit`。',
  try: '异常处理块开始：`try:`，后接 `except` / `else` / `finally`。',
  except: '异常捕获分支：`except ValueError as e:`；`except Exception` 捕获 Exception 子树。',
  finally: '收尾块：无论正常返回还是异常都会执行。',
  raise: '抛出异常，例如 `raise ValueError.new("bad")`。',
  var: '变量/字段声明，必须带显式类型注解：`var x: int = 1`。',
  func: '函数或方法声明：`func name(args) -> ReturnType:`；方法无体（无冒号）时是抽象方法。',
  class: '类声明：`class Name:`；支持 `extends` 单继承、`implements` 接口、`uses` trait。',
  extends: '声明类的基类，写在类体开头的独立行：`extends Base`。',
  uses: '在类/抽象类/trait 中混入一个 trait，写在类体开头的独立行：`uses Trait`。',
  signal: 'signal 事件声明（只能在类/抽象类/trait/interface 中）：`signal name(params)`；用 `emit` / `connect` / `disconnect` / `is_connected` 操作。',
  const: '编译期常量声明，必须有类型注解与常量初始化器：`const NAME: int = 10`。',
  static: '静态成员修饰符：`static func` / `static var` / `static const` 属于类型而非实例。',
  enum: '枚举声明：`enum Color { RED, GREEN = 3, BLUE }`；成员按声明顺序获得整数值。',
  trait: 'trait 声明：`trait Name:`；通过 `uses` 把成员复制混入类（不是类型）。',
  abstract: '抽象类修饰符：`abstract class Shape:`；抽象方法写成无冒号无函数体的头行。',
  interface: 'interface 声明：`interface Name:`；类用 `implements` 实现，成员方法无函数体。',
  implements: '声明类实现的接口，写在类体开头的独立行：`implements I, J`。',
  import: '模块导入关键字；推荐写法 `from utils import add`。',
  from: '模块导入的起点：`from std.fs import read_text, write_text` / `from utils import add`。',
  as: '别名或类型转换：`except ValueError as e`、`from utils import add as plus`、`value as Type`。',
  and: '逻辑与（短路求值）。',
  or: '逻辑或（短路求值）。',
  not: '逻辑非；也用于 `not in` / `is not`。',
  in: '成员测试或 for 遍历关键字：`x in xs` / `for x in xs:` / `not in`。',
  is: '身份/类型测试：`value is Type`、`value is not null`、`x is Trait`。',
  await: '挂起当前任务，等待 Task 完成并交付结果：`var x: int = await task`；只能出现在异步（含 await 的）调用图内。',
  async: '异步函数/方法修饰符：`async func name(...)`；异步函数体可包含 await，返回 Task[T]。',
  out: '输出参数修饰符：`func f(out x: int)`；调用处也写 `out`，用于带回额外结果。',
  true: 'bool 字面量 true。',
  false: 'bool 字面量 false。',
  null: '空值字面量；用于 `T?` 可空类型。',
  self: '当前实例的引用；在方法体中访问本类字段、方法与 signal。',
  super: '基类子对象引用：`super.method(...)`、`super._init(...)`；只能在类方法中使用。'
};

const TYPE_DOCS = {
  int: '`int`：任意精度整数（BigInt）。字面量支持十/十六/二/八进制与 `_` 分隔；`/` 产生 float，整数除法用 `//`。',
  float: '`float`：双精度浮点数。',
  bool: '`bool`：`true` / `false`。',
  String: '`String`：不可变 Unicode 字符串（UTF-8 存储）；支持 `len`、下标、`+`、`==`、`in`、遍历及 split/trim/starts_with/ends_with 等方法。',
  void: '`void`：函数无返回值。',
  any: '`any`：动态类型，只读动态面；公开 API 不能使用 any（AnyNotAllowed）。',
  Array: '`Array[T]`：可变数组容器（引用语义）；`append(v)` / `pop() -> T`；下标从 0 开始。',
  Dictionary: '`Dictionary[K, V]`：插入有序哈希字典；`get(k, default)` / `keys()` / `values()`；键必须可哈希。',
  Tuple: '`Tuple[T1, T2, ...]`：不可变定长元组；`Tuple[T, ...]` 为变长同类型，`Tuple[]` 为空元组。',
  Set: '`Set[T]`：插入有序集合；`add(v)` / `remove(v) -> bool`；元素必须可哈希。',
  Range: '`Range`：整数范围值；通常由 `range(...)` 产生，可 `len`、可迭代。',
  Callable: '`Callable`：可调用值（函数引用 / 绑定方法）；可通过函数名或 `obj.method` 取得。',
  Task: '`Task[T]`：可等待的任务值；由含 await 的调用、`async func` 返回值或 `std.async.spawn[T]` 产生。',
  BaseException: '预置异常根类 `BaseException`；可捕获最广。',
  Exception: '预置异常基类 `Exception`；其子类可用 `except Exception` 统一捕获。',
  ValueError: '预置异常类 `ValueError`：值不合法。',
  TypeError: '预置异常类 `TypeError`：类型不匹配。',
  KeyError: '预置异常类 `KeyError`：字典缺失键。',
  IndexError: '预置异常类 `IndexError`：下标越界。',
  RuntimeError: '预置异常类 `RuntimeError`：一般运行期错误。',
  StopIteration: '预置异常类 `StopIteration`：迭代结束。',
  ZeroDivisionError: '预置异常类 `ZeroDivisionError`：整数除零。',
  FileNotFoundError: '预置异常类 `FileNotFoundError`：文件不存在。',
  OSError: '预置异常类 `OSError`：I/O 错误家族。',
  TimeoutError: '预置异常类 `TimeoutError`：超时。',
  ConnectionError: '预置异常类 `ConnectionError`：连接失败。',
  PermissionError: '预置异常类 `PermissionError`：权限不足。',
  NotImplementedError: '预置异常类 `NotImplementedError`：未实现。',
  AssertionError: '预置异常类 `AssertionError`：`assert` 失败。',
  AttributeError: '预置异常类 `AttributeError`：属性不存在。',
  NameError: '预置异常类 `NameError`：名字未定义。',
  EOFError: '预置异常类 `EOFError`：输入提前结束。',
  'std.async.CancelledError': '`std.async.CancelledError`：直接继承 BaseException（不是 Exception 子类），取消相关错误类型。'
};

// API_DOCS covers every builtin / std / container / signal operation, keyed by
// the member name (type-only members such as CancelledError included).
const API_DOCS = {};
for (const entry of BUILTIN_FUNCTIONS) API_DOCS[entry.name] = entry.doc;
for (const ns of Object.keys(STD_APIS)) {
  for (const entry of STD_APIS[ns]) API_DOCS[entry.name] = entry.doc;
}
for (const entry of CONTAINER_METHODS) API_DOCS[entry.name] = entry.doc;

module.exports = {
  KEYWORDS,
  TYPES,
  EXCEPTIONS,
  BUILTIN_FUNCTIONS,
  STD_NAMESPACES,
  STD_APIS,
  CONTAINER_METHODS,
  ANNOTATIONS,
  KEYWORD_DOCS,
  TYPE_DOCS,
  API_DOCS
};

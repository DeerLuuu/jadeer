# -*- coding: utf-8 -*-
# t4: generator for the oop_* fixtures (kept for reproducibility; idempotent).
import os

root = os.path.dirname(os.path.abspath(__file__))

files = {}
files["oop_abstract_basic.jde"] = '''abstract class Shape:
    var tag: String = "s"
    func _init(t: String) -> void:
        self.tag = t
    func area() -> int
    func name() -> String

abstract class NamedShape:
    extends Shape
    func name() -> String

class Square:
    extends NamedShape
    func _init(t: String) -> void:
        super._init(t)
    func area() -> int:
        return 4
    func name() -> String:
        return "sq:" + self.tag

class BoxShape:
    extends Shape
    func _init(t: String) -> void:
        super._init(t)
    func area() -> int:
        return 6
    func name() -> String:
        return "box:" + self.tag

func main() -> void:
    var xs: Array[Shape] = [Square.new("a"), BoxShape.new("b")]
    for x in xs:
        print(x.area())
        print(x.name())
        print(x.tag)
    var sq: Shape = Square.new("q")
    print(sq is Square)
    print(sq is Shape)
    print(sq is BoxShape)
'''

files["oop_abstract_generic.jde"] = '''abstract class Repo[T]:
    func find(id: int) -> T
    func pick[U](x: U) -> U
    func first(x: T) -> T:
        return x

class IntRepo:
    extends Repo[int]
    var v: int = 9
    func find(id: int) -> int:
        return self.v + id
    func pick[U](x: U) -> U:
        return x

class StrRepo:
    extends Repo[String]
    func find(id: int) -> String:
        return "s"
    func pick[U](x: U) -> U:
        return x

func show[T: Repo[int]](r: T) -> int:
    return r.find(2)

func main() -> void:
    var r: Repo[int] = IntRepo.new()
    print(r.find(1))
    print(r.pick[int](4))
    print(r.first(7))
    print(show[IntRepo](IntRepo.new()))
    var s: Repo[String] = StrRepo.new()
    print(s.find(0))
    print(s.pick[String]("ok"))
'''

files["oop_trait_basic.jde"] = '''trait Base:
    var x: int = 1
    func a() -> int:
        return self.x
    const K: int = 9

trait Mid:
    uses Base
    var y: int = 2
    func b() -> int:
        return self.a() + self.y + K

trait Left:
    uses Base
    func l() -> int:
        return 1

trait Right:
    uses Base
    func r() -> int:
        return 2

trait Hook:
    func who() -> String:
        return "trait"
    func call_who() -> String:
        return self.who()

trait Stat:
    static var count: int = 0
    static func bump() -> int:
        count = count + 1
        return count

class Base1:
    func ping() -> int:
        return 10
    var basev: int = 3

trait Over:
    func ping() -> int:
        return 20
    var basev: int = 3

class C:
    uses Mid
    uses Left
    uses Right
    uses Hook
    uses Stat
    func who() -> String:
        return "class"

class D:
    extends Base1
    uses Stat
    uses Over
    func base_ping() -> int:
        return super.ping()

func main() -> void:
    var c: C = C.new()
    print(c.x)
    print(c.a())
    print(c.b())
    print(c.l() + c.r())
    print(c.who())
    print(c.call_who())
    print(C.K)
    print(C.bump())
    print(C.bump())
    print(D.bump())
    print(c is Mid)
    print(c is Hook)
    print(c is Base)
    var d: D = D.new()
    print(d.ping())
    print(d.base_ping())
    print(d.basev)
    print(d is Over)
    print(d is Base1)
'''

files["oop_trait_static_order.jde"] = '''var order: Array[String] = []

func mark(s: String) -> int:
    order.append(s)
    return len(order)

trait T:
    var tf: int = mark("trait-field")
    static var ts: int = mark("trait-static")
    const K: int = 7

trait Own:
    var tf2: int = mark("own-trait-field")

class Base:
    var bf: int = mark("base-field")

class C:
    extends Base
    uses T
    uses Own
    var cf: int = mark("class-field")
    static var cs: int = mark("class-static")

func main() -> void:
    var c: C = C.new()
    print(c.tf + c.tf2)
    print(C.K)
    for s in order:
        print(s)
'''

files["oop_interface_basic.jde"] = '''interface Named:
    var name: String
    func label() -> String

interface Aged:
    var age: int
    func older(n: int) -> int

class Person:
    implements Named
    var name: String = "p"
    func label() -> String:
        return "P:" + self.name

class Robot:
    implements Named, Aged
    var serial: int = 0
    var age: int = 3
    var name: String = "r"
    func label() -> String:
        return "R:" + self.name
    func older(n: int) -> int:
        return self.age + n

func show(n: Named) -> String:
    return n.label() + "/" + n.name

func main() -> void:
    var a: Named = Person.new()
    var b: Named = Robot.new()
    print(a.label())
    a.name = "q"
    print(a.name)
    print(show(a))
    print(show(b))
    var xs: Array[Named] = [Person.new(), Robot.new()]
    xs[0].name = "z"
    print(xs[0].name)
    for x in xs:
        print(x.label())
    var g: Aged = Robot.new()
    g.age = 9
    print(g.age)
    print(g.older(1))
    print(b is Robot)
    print(a is Robot)
    print(a is Named)
    var rb: Robot = b as Robot
    print(rb.name)
'''

files["oop_interface_explicit.jde"] = '''interface I:
    func f() -> int
    func g(n: int) -> int

class A:
    implements I
    func I.f() -> int:
        return 5
    func g(n: int) -> int:
        return n + 1

class B:
    extends A
    func I.f() -> int:
        return 6

class C:
    implements I
    func f() -> int:
        return 7
    func g(n: int) -> int:
        return n + 2

func call_i(x: I) -> int:
    return x.f() + x.g(1)

func main() -> void:
    var a: I = A.new()
    var b: I = B.new()
    var c: I = C.new()
    print(call_i(a))
    print(call_i(b))
    print(call_i(c))
    print(a.f())
'''

files["oop_interface_inherit.jde"] = '''interface A:
    func a() -> int

interface B:
    extends A
    func b() -> int

interface C:
    extends B
    var tag: String

class Impl:
    implements C
    var tag: String = "t"
    func a() -> int:
        return 1
    func b() -> int:
        return 2

func use_a(x: A) -> int:
    return x.a()

func main() -> void:
    var c: C = Impl.new()
    print(c.a() + c.b())
    print(use_a(c))
    var b: B = c
    var a: A = b
    print(a.a())
    print(c.tag)
    c.tag = "u"
    print(c.tag)
    print(c is A)
    print(c is B)
    print(c is C)
    var anyv: any = c
    print(anyv is C)
    var back: A = anyv as A
    print(back.a())
'''

files["oop_interface_generic.jde"] = '''interface Boxed[T]:
    var value: T
    func get() -> T

interface Pair[A, B]:
    extends Boxed[A]
    func second() -> B

class IntBox:
    implements Boxed[int]
    var value: int = 0
    func get() -> int:
        return self.value

class IntStrPair:
    implements Pair[int, String]
    var value: int = 3
    func get() -> int:
        return self.value
    func second() -> String:
        return "s"

func main() -> void:
    var p: Pair[int, String] = IntStrPair.new()
    print(p.get())
    print(p.second())
    p.value = 6
    print(p.value)
    var b: Boxed[int] = p
    print(b.get())
    var a: any = b
    print(a is Boxed[int])
    print(a is Boxed[String])
    var pn: Boxed[int]? = p
    if pn != null:
        print(pn.get())
'''

files["oop_generic_combos.jde"] = '''interface Boxed[T]:
    var value: T
    func get() -> T

trait Shown:
    func show() -> String:
        return "shown"
    var value: int = 4
    func get() -> int:
        return self.value

abstract class Base[T]:
    func first(x: T) -> T

class Cell[T]:
    extends Base[T]
    uses Shown
    implements Boxed[int]
    func first(x: T) -> T:
        return x
    func pair(a: T, b: T) -> T:
        return b

class StrCell:
    extends Base[String]
    func first(x: String) -> String:
        return x + "!"

func main() -> void:
    var c: Cell[int] = Cell[int].new()
    print(c.first(3))
    print(c.pair(1, 2))
    print(c.show())
    print(c.get())
    print(c.value)
    c.value = 8
    print(c.value)
    var b: Boxed[int] = c
    print(b.get())
    var abs: Base[int] = c
    print(abs.first(5))
    var s: StrCell = StrCell.new()
    print(s.first("hi"))
    var sa: Base[String] = s
    print(sa.first("ok"))
'''

proj1_lib = '''interface Named:
    var name: String
    func label() -> String

interface Boxed[T]:
    func get() -> T

interface Advanced:
    extends Named
    func level() -> int
'''
proj1_main = '''from lib import Named, Boxed, Advanced

class P:
    implements Advanced
    var name: String = "p"
    func label() -> String:
        return "P:" + self.name
    func level() -> int:
        return 1

class IntBox:
    implements Boxed[int]
    var v: int = 5
    func get() -> int:
        return self.v

class Explicit:
    implements Named
    var name: String = "e"
    func Named.label() -> String:
        return "E:" + self.name

func main() -> void:
    var n: Named = P.new()
    print(n.label())
    print(n.name)
    var a: Advanced = P.new()
    print(a.level())
    var b: Boxed[int] = IntBox.new()
    print(b.get())
    var e: Named = Explicit.new()
    print(e.label())
    var anyv: any = b
    print(anyv is Boxed[int])
'''

proj2_lib = '''trait Greet:
    func greet() -> String:
        return "hi"

trait Loud:
    uses Greet
    func loud() -> String:
        return self.greet() + "!"
'''
proj2_main = '''class Box[T]:
    uses Loud
    var items: Array[T] = []

class Base:
    uses Greet
    var tag: String = "b"

class Sub:
    extends Base

func main() -> void:
    var b: Box[int] = Box[int].new()
    print(b.greet())
    print(b.loud())
    print(b is Loud)
    print(b is Greet)
    var s: Sub = Sub.new()
    print(s.greet())
    print(s is Greet)
'''

negs = {
    "oop_neg_abstract_instantiate.jde": ("abstract class A:\n    func f() -> int\nfunc main() -> void:\n    var a: A = A.new()\n", "InstantiateAbstractClass"),
    "oop_neg_abstract_unimplemented.jde": ("abstract class A:\n    func f() -> int\nclass C:\n    extends A\nfunc main() -> void:\n    pass\n", "UnimplementedAbstractMethod"),
    "oop_neg_bodyless_plain.jde": ("class A:\n    func f() -> int\nfunc main() -> void:\n    pass\n", "AbstractMethodNotAllowed"),
    "oop_neg_abstract_static.jde": ("abstract class A:\n    static func f() -> int\nfunc main() -> void:\n    pass\n", "InvalidAbstractMethod"),
    "oop_neg_reabstract.jde": ("class A:\n    func f() -> int:\n        return 1\nabstract class B:\n    extends A\n    func f() -> int\nfunc main() -> void:\n    pass\n", "InvalidAbstractMethod"),
    "oop_neg_trait_unknown.jde": ("class C:\n    uses Nope\nfunc main() -> void:\n    pass\n", "UnknownTrait"),
    "oop_neg_trait_conflict.jde": ("trait A:\n    func f() -> int:\n        return 1\ntrait B:\n    func f() -> int:\n        return 2\nclass C:\n    uses A\n    uses B\nfunc main() -> void:\n    pass\n", "TraitMemberConflict"),
    "oop_neg_trait_cycle.jde": ("trait A:\n    uses B\ntrait B:\n    uses A\nclass C:\n    uses A\nfunc main() -> void:\n    pass\n", "TraitUseCycle"),
    "oop_neg_trait_as_type.jde": ("trait T:\n    func f() -> int:\n        return 1\nfunc g(x: T) -> void:\n    pass\nfunc main() -> void:\n    pass\n", "InvalidTraitUse"),
    "oop_neg_trait_own_conflict.jde": ("trait T:\n    func m() -> int:\n        return 2\nclass C:\n    uses T\n    func m() -> String:\n        return \"x\"\nfunc main() -> void:\n    pass\n", "TraitMemberConflict"),
    "oop_neg_trait_base_conflict.jde": ("trait T:\n    const K: int = 1\nclass Base:\n    const K: int = 2\nclass C:\n    extends Base\n    uses T\nfunc main() -> void:\n    pass\n", "TraitMemberConflict"),
    "oop_neg_interface_missing.jde": ("interface I:\n    func f() -> int\nclass C:\n    implements I\nfunc main() -> void:\n    pass\n", "InterfaceNotSatisfied"),
    "oop_neg_interface_mismatch.jde": ("interface I:\n    func f() -> int\nclass C:\n    implements I\n    func f() -> String:\n        return \"x\"\nfunc main() -> void:\n    pass\n", "InterfaceImplementationMismatch"),
    "oop_neg_explicit_wrong.jde": ("interface I:\n    func f() -> int\nclass C:\n    implements I\n    func f() -> int:\n        return 1\n    func I.g() -> int:\n        return 1\nfunc main() -> void:\n    pass\n", "InvalidExplicitInterfaceImplementation"),
    "oop_neg_explicit_static.jde": ("interface I:\n    func f() -> int\nclass C:\n    implements I\n    static func I.f() -> int:\n        return 1\nfunc main() -> void:\n    pass\n", "InvalidExplicitInterfaceImplementation"),
    "oop_neg_interface_duplicate.jde": ("interface I:\n    func f() -> int\nclass C:\n    implements I, I\n    func f() -> int:\n        return 1\nfunc main() -> void:\n    pass\n", "DuplicateInterface"),
    "oop_neg_interface_conflict.jde": ("interface A:\n    func f() -> int\ninterface B:\n    func f() -> int\ninterface C:\n    extends A, B\nfunc main() -> void:\n    pass\n", "InterfaceMemberConflict"),
    "oop_neg_interface_parent.jde": ("class X:\n    var v: int = 1\ninterface I:\n    extends X\n    func f() -> int\nfunc main() -> void:\n    pass\n", "InvalidInterfaceParent"),
    "oop_neg_implements_non_interface.jde": ("class X:\n    var v: int = 1\nclass C:\n    implements X\nfunc main() -> void:\n    pass\n", "InvalidImplementedType"),
    "oop_neg_interface_instantiate.jde": ("interface I:\n    func f() -> int\nfunc main() -> void:\n    var i: I = I.new()\n", "InstantiateInterface"),
    "oop_neg_underscore_property.jde": ("interface I:\n    var _x: int\nfunc main() -> void:\n    pass\n", "InvalidInterfaceMember"),
    "oop_neg_exception_combo.jde": ("class E:\n    extends Exception\n    func _init(message: String) -> void:\n        super._init(message)\ntrait T:\n    func f() -> int:\n        return 1\nclass Bad:\n    extends E\n    uses T\nfunc main() -> void:\n    pass\n", "UnsupportedExceptionClass"),
}


def main():
    for name, content in files.items():
        with open(os.path.join(root, name), "w", encoding="utf-8", newline="\n") as handle:
            handle.write(content)
    for name, (content, _code) in negs.items():
        with open(os.path.join(root, name), "w", encoding="utf-8", newline="\n") as handle:
            handle.write(content)
    for d in ["oop_project_iface", "oop_project_trait"]:
        os.makedirs(os.path.join(root, d), exist_ok=True)
    with open(os.path.join(root, "oop_project_iface", "lib.jde"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(proj1_lib)
    with open(os.path.join(root, "oop_project_iface", "main.jde"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(proj1_main)
    with open(os.path.join(root, "oop_project_trait", "lib.jde"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(proj2_lib)
    with open(os.path.join(root, "oop_project_trait", "main.jde"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(proj2_main)
    print("wrote", len(files), "positive,", len(negs), "negative, 2 projects")


if __name__ == "__main__":
    main()

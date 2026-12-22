extends Node2D

signal scored(points: int)

@export var score := 0
@export var target: Node2D
var jumps := 0
var clicks: Array[Vector2] = []


func _ready() -> void:
	print("main is ready")


func _unhandled_input(event: InputEvent) -> void:
	if event.is_action_pressed("jump"):
		jumps += 1
	if event is InputEventMouseButton and event.pressed:
		clicks.append(event.position)


func add_score(points: int, factor := 1) -> int:
	var gained := points * factor
	score += gained
	scored.emit(gained)
	return score


func _on_scored(points: int) -> void:
	print("scored ", points)


func break_something() -> void:
	var nothing: Node = null
	nothing.get_name()

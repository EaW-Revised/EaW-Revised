# Plays and stops short generated sounds, as the startup movies do, and frees the player at once.
# `keep`: the playback holds its generator (what the viewer does). `free`: it does not, which can freeze the engine.
extends SceneTree

const ROUNDS := 10000
var keep := false
var tick := 0
var player: AudioStreamPlayer
var generator: AudioStreamGenerator
var filler: Array[PackedByteArray] = []

func _initialize() -> void:
	keep = "keep" in OS.get_cmdline_user_args()

func _process(_delta: float) -> bool:
	if player == null:
		generator = AudioStreamGenerator.new()
		generator.mix_rate = 48000
		generator.buffer_length = 0.5
		player = AudioStreamPlayer.new()
		player.stream = generator
		root.add_child(player)
		player.play()
		var playback: AudioStreamGeneratorPlayback = player.get_stream_playback()
		if keep:
			playback.set_meta("generator", generator)
		var samples := PackedVector2Array()
		samples.resize(4000)
		playback.push_buffer(samples)
	else:
		filler = []
		player.stop()
		player.free()
		player = null
		generator = null
		# Memory blocks of about the generator's size, filled, take the place of whatever was freed.
		for size in range(480, 800, 16):
			for count in 12:
				var block := PackedByteArray()
				block.resize(size)
				block.fill(0x7f)
				filler.append(block)
	tick += 1
	if tick == ROUNDS:
		print("rounds done")
	return tick >= ROUNDS

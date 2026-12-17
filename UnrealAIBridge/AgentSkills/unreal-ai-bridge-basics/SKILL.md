---
name: unreal-ai-bridge-basics
description: "Non-obvious details for building with the Unreal AI Bridge tools: Blueprint graph pin and event names, material node inputs and outputs, and checks that catch silent failures. Read before editing Blueprint graphs or material graphs."
---

## Blueprint graphs

- Flow: create_blueprint, then add_component / add_variable, then add_node (an event first), add_node for the calls, connect_pins, compile_blueprint. Read the compiler messages it returns. Class defaults are set with ObjectTools.set_properties on the `default_object` path from get_blueprint; component settings on the component `template` path.
- Exec pins are `execute` (in) and `then` (out). Branch: `Condition` in, `then` = True, `else` = False. Sequence outputs: `then_0`, `then_1`, ... A member call's target is `self`; return values are `ReturnValue`. Variable Get's output and Variable Set's input use the variable name; Set's output is `Output_Get`. Cast results are named `As<Class>`: read the exact name from the returned pins.
- Actor events are overrides of `Receive...` functions: BeginPlay, Tick (output `DeltaSeconds`), ActorBeginOverlap (output `OtherActor`), Hit, AnyDamage. Component events (a Box's OnComponentBeginOverlap) use node_type component_event and need the Blueprint compiled after the component was added.
- Many actor functions are exposed as `K2_` versions (`K2_SetActorLocation`, `K2_GetActorLocation`, `K2_DestroyActor`); function_call finds them by the short name too. Print String is `KismetSystemLibrary.PrintString` (input `InString`). Latent nodes (Delay, timelines) only work in event graphs, not functions.
- A clean compile does not mean the logic runs: exec chains must start at an event. Read the graph back with get_graph after wiring and check every node you added is connected.

## Materials

- Most expressions have one unnamed output: pass an empty output name. TextureSample outputs `RGB`, `R`, `G`, `B`, `A`. Inputs: Multiply/Add `A`, `B`; Lerp `A`, `B`, `Alpha`.
- Common node properties: Constant `R`; Constant3Vector `Constant` ([r, g, b]); ScalarParameter `ParameterName`, `DefaultValue`; VectorParameter `ParameterName`, `DefaultValue` ([r, g, b, a]); TextureSample `Texture`.
- Nothing changes on screen until recompile_material. For variations, make one parameterized material plus MaterialInstanceConstant assets and change their parameters.

## Levels

- Blockout meshes: /Engine/BasicShapes/Cube, Sphere, Cylinder, Cone and Plane, 100 cm across at scale 1.
- A level renders black without light: add DirectionalLight, SkyLight, SkyAtmosphere (and ExponentialHeightFog), or create it with LevelTools.new_level template basic.
- Put things on the ground with ActorTools.raycast pointing down from above the spot.
- Verify visual work: ViewportTools.set_camera with look_at, then take_screenshot.
- To see a Blueprint graph, a material graph or any other editor, open it with EditorTools.open_asset_editor, then take_screenshot with source editor. Its result lists the open windows; pass window to capture one that opened separately.
- Test gameplay with PlayTools.start_play. A level without a PlayerStart spawns the player at the world origin, so add one or pass from_camera or location.

const assert = require("node:assert/strict");
const test = require("node:test");
const { FORM_TEMPLATES, createFormTemplate, createGameTemplate, generateSceneSource, generateUISource } = require("../dist/shared.cjs");

test("UI Maker emits escaped, runnable source for its controls", () => {
  const source = generateUISource({
    title: 'Ada"s window',
    width: 400,
    height: 240,
    elements: [
      {
        type: "label",
        text: "Name",
        x: 10,
        y: 12,
        width: 140,
        height: 30
      },
      {
        type: "button",
        text: "Say hello",
        message: "Hello, \"Ada\"",
        x: 10,
        y: 50,
        width: 120,
        height: 32
      }
    ]
  });

  assert.match(source, /window "Ada\\"s window" 400 240/);
  assert.match(source, /ui_label "Name" 10 12 140 30/);
  assert.match(source, /ui_button "Say hello" 10 50 120 32 "Hello, \\"Ada\\""/);
  assert.ok(source.endsWith("halt\n"));
});

test("3D Editor emits scenes and rejects malformed geometry", () => {
  const source = generateSceneSource({
    title: "Scene",
    width: 640,
    height: 480,
    cameraX: 0,
    cameraY: 2,
    cameraZ: 12,
    objects: [
      {
        type: "box",
        x: 0,
        y: 0,
        z: 0,
        size: 2,
        color: "#F15B40"
      },
      {
        type: "sphere",
        x: 3,
        y: 0,
        z: 0,
        size: 1,
        color: "#38A6D8"
      }
    ]
  });

  assert.match(source, /ui_scene3d 0 0 640 480/);
  assert.match(source, /ui_box3d 0 0 0 2 2 2 "#F15B40"/);
  assert.match(source, /ui_sphere3d 3 0 0 1 "#38A6D8"/);
  assert.throws(
    () => generateSceneSource({
      title: "Invalid",
      width: 640,
      height: 480,
      cameraX: 0,
      cameraY: 0,
      cameraZ: 12,
      objects: [{ type: "box", x: 0, y: 0, z: 0, size: -1, color: "red" }]
    }),
    /positive number|#RRGGBB/
  );
});

test("UI Maker emits bindings and rejects duplicate IDs", () => {
  const element = {
    type: "input", text: "Name", x: 8, y: 8, width: 100, height: 30,
    id: "name", binding: "username", color: "#dce7f5"
  };
  const spec = { title: "Test", width: 300, height: 200, elements: [element] };
  const source = generateUISource(spec);
  assert.match(source, /^text username ""\nimport ui/m);
  assert.match(source, /ui_color "#dce7f5"\nui_input "Name" 8 8 100 30\nui_id "name"\nui_bind "name" username/);
  assert.throws(() => generateUISource({ ...spec, elements: [element, element] }), /Duplicate control ID/);
  assert.throws(() => generateUISource({ ...spec, elements: [{ ...element, binding: "bad name" }] }), /Invalid binding/);
});

test("3D Editor generates each additional primitive", () => {
  const types = ["cylinder", "cone", "torus", "plane"];
  const source = generateSceneSource({
    title: "Shapes", width: 320, height: 240, cameraX: 0, cameraY: 0, cameraZ: 12,
    objects: types.map((type) => ({ type, x: 0, y: 0, z: 0, size: 2, color: "#123456" }))
  });
  for (const type of types) assert.match(source, new RegExp(`ui_${type}3d `));
});

test("3D Editor generates physics and rejects missing or duplicate IDs", () => {
  const object = {
    type: "box", x: 0, y: 1, z: 0, size: 2, color: "#123456",
    id: "box1", mass: 2, bounce: 0.5, vx: 3, spin: 4
  };
  const spec = {
    title: "Physics", width: 320, height: 240,
    cameraX: 0, cameraY: 0, cameraZ: 12, gravityY: -9.8,
    objects: [object]
  };
  const source = generateSceneSource(spec);
  assert.match(source, /ui_gravity3d 0 -9.8 0/);
  assert.match(source, /ui_id "box1"\nui_physics3d "box1" 2 0.5\nui_velocity3d "box1" 3 0 0\nui_spin3d "box1" 4/);
  assert.throws(() => generateSceneSource({ ...spec, objects: [object, object] }), /Duplicate object ID/);
  assert.throws(() => generateSceneSource({ ...spec, objects: [{ ...object, id: "" }] }), /require an object ID/);
  assert.throws(() => generateSceneSource({ ...spec, objects: [{ ...object, bounce: 2 }] }), /bounce/);
});

test("starter forms produce unique controls and valid source", () => {
  for (const name of Object.keys(FORM_TEMPLATES)) {
    const form = createFormTemplate(name);
    assert.ok(form.elements.length > 1, name);
    assert.doesNotThrow(() => generateUISource(form), name);
    assert.ok(form.elements.every((item) => item.x + item.width <= form.width), name);
    assert.ok(form.elements.every((item) => item.y + item.height <= form.height), name);
  }
});

test("3D models retain a safely quoted OBJ path", () => {
  const source = generateSceneSource({
    title: "Model", width: 320, height: 240, cameraX: 0, cameraY: 0, cameraZ: 12,
    objects: [{ type: "model", path: "C:\\models\\box.obj", x: 1, y: 2, z: 3, size: 2, color: "#123456", id: "mesh" }]
  });
  assert.match(source, /ui_mesh3d "C:\\\\models\\\\box.obj" 1 2 3 2 "#123456"\nui_id "mesh"/);
  assert.throws(() => generateSceneSource({
    title: "Model", width: 320, height: 240, cameraX: 0, cameraY: 0, cameraZ: 12,
    objects: [{ type: "model", x: 0, y: 0, z: 0, size: 1, color: "#123456" }]
  }), /OBJ model path/);
});

test("2D game starter generates a physics scene matching the Mac layout", () => {
  const source = generateUISource(createGameTemplate());
  assert.match(source, /^set frames 0\nset hits 0\nimport ui\nwindow "2D Game" 480 300\nui_scene2d 0 0 480 300\n/);
  assert.match(source, /ui_circle2d "player" 56 128 36 "#32C8B2"\nui_physics2d "player" 0 0.25/);
  assert.match(source, /ui_rect2d "orb" 328 96 30 30 "#FF7059"\nui_physics2d "orb" 1 0.8/);
  assert.throws(() => generateUISource({ title: "g", width: 100, height: 100, elements: [{ type: "rect2d", text: "r", x: 0, y: 0, width: 5, height: 5 }] }), /require an ID/);
});

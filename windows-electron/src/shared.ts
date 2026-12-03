export interface UIElementSpec {
  type: "label" | "input" | "button" | "circle2d" | "rect2d";
  text: string;
  x: number;
  y: number;
  width: number;
  height: number;
  message?: string;
  id?: string;
  binding?: string;
  color?: string;
}

export interface UISpec {
  title: string;
  width: number;
  height: number;
  elements: UIElementSpec[];
}

export const FORM_TEMPLATES = {
  Welcome: { headline: "Welcome to your app", fields: [], buttons: ["Continue"] },
  "Sign In": { headline: "Welcome back", fields: ["Email", "Password"], buttons: ["Sign in"] },
  "Sign Up": { headline: "Create your account", fields: ["Name", "Email", "Password"], buttons: ["Create account"] },
  "Contact Form": { headline: "Send us a message", fields: ["Name", "Email", "Subject", "Message"], buttons: ["Send"] },
  Feedback: { headline: "How did we do?", fields: ["Your feedback"], buttons: ["Submit", "Cancel"] },
  Search: { headline: "Find what you need", fields: ["Search terms"], buttons: ["Search", "Clear"] },
  Settings: { headline: "Preferences", fields: ["Theme", "Language", "Notifications"], buttons: ["Save", "Cancel"] },
  Calculator: { headline: "Quick calculator", fields: ["First number", "Second number"], buttons: ["Add", "Subtract", "Multiply", "Divide"] },
  Counter: { headline: "Counter", fields: ["Starting value"], buttons: ["-", "Reset", "+"] },
  Stopwatch: { headline: "00:00.0", fields: [], buttons: ["Start", "Lap", "Reset"] },
  "To-do List": { headline: "Today's tasks", fields: ["Add a task"], buttons: ["Add", "Remove"] },
  Notes: { headline: "Quick notes", fields: ["Note title", "Write a note"], buttons: ["Save", "New note"] },
  Profile: { headline: "Your profile", fields: ["Display name", "Email", "About you"], buttons: ["Edit profile"] },
  "Main Menu": { headline: "Choose an option", fields: [], buttons: ["New", "Open", "Settings", "Quit"] },
  Quiz: { headline: "Question 1", fields: ["Your answer"], buttons: ["Check", "Next"] },
  "Tip Calculator": { headline: "Split a bill", fields: ["Bill amount", "Tip percent", "Number of people"], buttons: ["Calculate"] },
  Temperature: { headline: "Temperature converter", fields: ["Degrees"], buttons: ["Celsius to Fahrenheit", "Fahrenheit to Celsius"] },
  "Unit Converter": { headline: "Convert a measurement", fields: ["Value", "From unit", "To unit"], buttons: ["Convert"] },
  "Music Player": { headline: "Now playing", fields: ["Track name"], buttons: ["Previous", "Play", "Next"] },
  Dashboard: { headline: "Overview", fields: ["Search dashboard"], buttons: ["Refresh", "Reports", "Help"] }
} satisfies Record<string, { headline: string; fields: string[]; buttons: string[] }>;

export const GAME_TEMPLATE_NAME = "2D Game";

export function createGameTemplate(): UISpec {
  return {
    title: GAME_TEMPLATE_NAME, width: 480, height: 300,
    elements: [
      { type: "circle2d", text: "Player", id: "player", color: "#32C8B2", x: 56, y: 128, width: 36, height: 36 },
      { type: "rect2d", text: "Orb", id: "orb", color: "#FF7059", x: 328, y: 96, width: 30, height: 30 }
    ]
  };
}

export function createFormTemplate(name: keyof typeof FORM_TEMPLATES): UISpec {
  const template = FORM_TEMPLATES[name];
  const height = Math.max(300, 180 + template.fields.length * 50 + (template.buttons.length > 2 ? 48 : 0));
  const color = "#dce7f5";
  const elements: UIElementSpec[] = [{
    type: "label", text: template.headline, id: "headline", color,
    x: 24, y: 24, width: 432, height: 34
  }];
  template.fields.forEach((text, index) => elements.push({
    type: "input", text, id: `input${index + 1}`, color,
    x: 24, y: 76 + index * 50, width: 432, height: 34
  }));
  const buttonWidth = (432 - (template.buttons.length - 1) * 8) / template.buttons.length;
  template.buttons.forEach((text, index) => elements.push({
    type: "button", text, id: `button${index + 1}`, color, message: `${text} selected`,
    x: Math.round(24 + index * (buttonWidth + 8)), y: height - 58,
    width: Math.round(buttonWidth), height: 34
  }));
  return { title: name, width: 480, height, elements };
}

export interface SceneObjectSpec {
  type: "box" | "sphere" | "cylinder" | "cone" | "torus" | "plane" | "model";
  path?: string;
  x: number;
  y: number;
  z: number;
  size: number;
  color: string;
  id?: string;
  mass?: number;
  bounce?: number;
  vx?: number;
  vy?: number;
  vz?: number;
  spin?: number;
}

export interface SceneSpec {
  title: string;
  width: number;
  height: number;
  cameraX: number;
  cameraY: number;
  cameraZ: number;
  gravityX?: number;
  gravityY?: number;
  gravityZ?: number;
  objects: SceneObjectSpec[];
}

function numberText(value: number, field: string, positive = false): string {
  if (!Number.isFinite(value) || (positive && value <= 0)) {
    throw new Error(`${field} must be a finite${positive ? " positive" : ""} number.`);
  }
  return String(value);
}

function quoted(value: string): string {
  return JSON.stringify(value);
}

function validateColor(color: string): void {
  if (!/^#[\da-f]{6}$/i.test(color)) {
    throw new Error("3D object colors must use the #RRGGBB format.");
  }
}

export function generateUISource(spec: UISpec): string {
  const width = numberText(spec.width, "Window width", true);
  const height = numberText(spec.height, "Window height", true);
  const bindings = new Set<string>();
  const ids = new Set<string>();
  for (const element of spec.elements) {
    const id = element.id?.trim();
    const binding = element.binding?.trim();
    if (id) {
      if (ids.has(id)) throw new Error(`Duplicate control ID: ${id}`);
      ids.add(id);
    }
    if (binding) {
      if (!id || element.type === "button") {
        throw new Error("Bindings require an ID on a label or input.");
      }
      if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(binding)) {
        throw new Error(`Invalid binding variable: ${binding}`);
      }
      bindings.add(binding);
    }
  }
  const hasGame2D = spec.elements.some((element) => element.type === "circle2d" || element.type === "rect2d");
  const lines = [
    ...Array.from(bindings, (binding) => `text ${binding} ""`),
    ...(hasGame2D ? ["set frames 0", "set hits 0"] : []),
    "import ui",
    `window ${quoted(spec.title)} ${width} ${height}`,
    ...(hasGame2D ? [`ui_scene2d 0 0 ${width} ${height}`] : [])
  ];

  for (const element of spec.elements) {
    const x = numberText(element.x, "Control X");
    const y = numberText(element.y, "Control Y");
    const controlWidth = numberText(element.width, "Control width", true);
    const controlHeight = numberText(element.height, "Control height", true);
    if (element.type === "circle2d" || element.type === "rect2d") {
      const shapeId = element.id?.trim();
      if (!shapeId) throw new Error("2D shapes require an ID.");
      validateColor(element.color ?? "#32C8B2");
      const shapeColor = quoted(element.color ?? "#32C8B2");
      if (element.type === "circle2d") {
        lines.push(`ui_circle2d ${quoted(shapeId)} ${x} ${y} ${controlWidth} ${shapeColor}`);
        lines.push(`ui_physics2d ${quoted(shapeId)} 0 0.25`);
      } else {
        lines.push(`ui_rect2d ${quoted(shapeId)} ${x} ${y} ${controlWidth} ${controlHeight} ${shapeColor}`);
        lines.push(`ui_physics2d ${quoted(shapeId)} 1 0.8`);
      }
      continue;
    }
    const common = `${quoted(element.text)} ${x} ${y} ${controlWidth} ${controlHeight}`;
    if (element.color) {
      validateColor(element.color);
      lines.push(`ui_color ${quoted(element.color)}`);
    }
    if (element.type === "label") {
      lines.push(`ui_label ${common}`);
    } else if (element.type === "input") {
      lines.push(`ui_input ${common}`);
    } else {
      lines.push(`ui_button ${common} ${quoted(element.message ?? element.text)}`);
    }
    const id = element.id?.trim();
    const binding = element.binding?.trim();
    if (id) lines.push(`ui_id ${quoted(id)}`);
    if (id && binding) lines.push(`ui_bind ${quoted(id)} ${binding}`);
  }

  lines.push("halt");
  return `${lines.join("\n")}\n`;
}

export function generateSceneSource(spec: SceneSpec): string {
  const width = numberText(spec.width, "Window width", true);
  const height = numberText(spec.height, "Window height", true);
  const lines = [
    "import ui",
    `window ${quoted(spec.title)} ${width} ${height}`,
    `ui_scene3d 0 0 ${width} ${height}`,
    `ui_camera3d ${numberText(spec.cameraX, "Camera X")} ${numberText(spec.cameraY, "Camera Y")} ${numberText(spec.cameraZ, "Camera Z")}`,
    "ui_light3d 4 6 8 900"
  ];
  const gravity = [spec.gravityX ?? 0, spec.gravityY ?? 0, spec.gravityZ ?? 0];
  if (gravity.some((value) => value !== 0)) {
    lines.push(`ui_gravity3d ${gravity.map((value) => numberText(value, "Gravity")).join(" ")}`);
  }

  const ids = new Set<string>();
  for (const object of spec.objects) {
    validateColor(object.color);
    const x = numberText(object.x, "Object X");
    const y = numberText(object.y, "Object Y");
    const z = numberText(object.z, "Object Z");
    const size = numberText(object.size, "Object size", true);
    if (object.type === "box") {
      lines.push(`ui_box3d ${x} ${y} ${z} ${size} ${size} ${size} ${quoted(object.color)}`);
    } else if (object.type === "sphere") {
      lines.push(`ui_sphere3d ${x} ${y} ${z} ${size} ${quoted(object.color)}`);
    } else if (object.type === "cylinder") {
      lines.push(`ui_cylinder3d ${x} ${y} ${z} ${size} ${size} ${quoted(object.color)}`);
    } else if (object.type === "cone") {
      lines.push(`ui_cone3d ${x} ${y} ${z} 0 ${size} ${size} ${quoted(object.color)}`);
    } else if (object.type === "torus") {
      lines.push(`ui_torus3d ${x} ${y} ${z} ${size} ${numberText(object.size / 4, "Pipe radius", true)} ${quoted(object.color)}`);
    } else if (object.type === "plane") {
      lines.push(`ui_plane3d ${x} ${y} ${z} ${size} ${size} ${quoted(object.color)}`);
    } else {
      if (!object.path?.trim()) throw new Error("An OBJ model path is required.");
      lines.push(`ui_mesh3d ${quoted(object.path)} ${x} ${y} ${z} ${size} ${quoted(object.color)}`);
    }
    const id = object.id?.trim();
    const hasMotion = object.mass !== undefined || object.spin !== undefined ||
      (object.vx ?? 0) !== 0 || (object.vy ?? 0) !== 0 || (object.vz ?? 0) !== 0;
    if (hasMotion && !id) throw new Error("Physics and spin require an object ID.");
    if (id) {
      if (ids.has(id)) throw new Error(`Duplicate object ID: ${id}`);
      ids.add(id);
      lines.push(`ui_id ${quoted(id)}`);
      if (object.mass !== undefined) {
        if (object.mass < 0 || object.mass > 10000 ||
            (object.bounce ?? 0.5) < 0 || (object.bounce ?? 0.5) > 1) {
          throw new Error("Mass must be 0–10000 and bounce must be 0–1.");
        }
        lines.push(`ui_physics3d ${quoted(id)} ${numberText(object.mass, "Mass")} ${numberText(object.bounce ?? 0.5, "Bounce")}`);
      }
      const velocity = [object.vx ?? 0, object.vy ?? 0, object.vz ?? 0];
      if (velocity.some((value) => value !== 0)) {
        lines.push(`ui_velocity3d ${quoted(id)} ${velocity.map((value) => numberText(value, "Velocity")).join(" ")}`);
      }
      if (object.spin !== undefined) {
        if (object.spin < 0.1 || object.spin > 3600) throw new Error("Spin must be 0.1–3600 seconds.");
        lines.push(`ui_spin3d ${quoted(id)} ${numberText(object.spin, "Spin")}`);
      }
    }
  }

  lines.push("halt");
  return `${lines.join("\n")}\n`;
}

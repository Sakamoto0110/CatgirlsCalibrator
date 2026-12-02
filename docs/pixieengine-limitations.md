# PixieEngine limits observed in 0.6.0.0

The public SDK supplied the standalone Window lifecycle, OpenGL loading, Camera3D projection and screen rays, 3D mesh upload and rendering, and screen-space shape, sprite and text rendering.

The public Window API creates and drives the GLFW window. A consumer-owned loop still has to feed input to pixie::Input. The SDK ships the GLFW DLL and omits GLFW headers and an exported standalone input binder. The application uses a small adapter for the loaded GLFW input ABI and keeps the interaction logic on pixie::Input. A generic follow-up would expose an input binder for a Pixie Window or Surface with framebuffer-coordinate conversion, ordered events and focus handling.

The public MeshRenderer3D receives per-mesh draws with a uniform material. The graph packs static node markers, line geometry and volume boundaries into a small set of meshes, and uploads a selected volume when selection changes. An instanced 3D marker pass and a batched 3D line pass would help with frequently changing or substantially larger graphs. The current neutral dataset uses the existing renderer.

The runtime exposes drawing primitives and font rendering. The project builds its inspector and pointer hit targets with those primitives. Latin-1 glyphs are supported by the public font atlas. Values outside that range are preserved in the dataset and displayed with replacement glyphs where needed.

The VAW SDK consumer test currently targets its fixed identity executable. The project retains that probe for governed SDK verification and checks the application through its own model and graphics tests. The application uses the delivered SDK and keeps these adapters in its own source tree.

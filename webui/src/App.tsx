type Panel = {
  title: string;
  state: string;
  description: string;
};

const panels: Panel[] = [
  {
    title: "实例",
    state: "未连接",
    description: "实例列表、启停与状态机由 C++ 内核提供，WebUI 通过控制器 API 接入。",
  },
  {
    title: "事件",
    state: "未连接",
    description: "事件总线已在内核实现；远程事件流使用 WSS + protobuf，计划 M2 接入。",
  },
  {
    title: "任务",
    state: "待实现",
    description: "Job Center 与任务进度将在 M2 提供查询、取消与重试能力。",
  },
];

export default function App() {
  return (
    <main className="shell">
      <header className="topbar">
        <div>
          <p className="eyebrow">Minecraft Server Manager</p>
          <h1>HMCSM WebUI</h1>
        </div>
        <span className="badge">M0 骨架</span>
      </header>

      <section className="notice">
        <strong>当前阶段说明</strong>
        <p>
          前端工程链路已可构建运行；控制器远程 API 尚未接入。页面中的数据区域在 M2
          连接真实内核前保持只读占位，不展示模拟数据。
        </p>
      </section>

      <section className="grid">
        {panels.map((panel) => (
          <article className="card" key={panel.title}>
            <div className="card-head">
              <h2>{panel.title}</h2>
              <span className="state">{panel.state}</span>
            </div>
            <p>{panel.description}</p>
          </article>
        ))}
      </section>

      <footer>
        本地优先 · SQLite WAL · WSS + TLS 1.3 + protobuf · React + TypeScript
      </footer>
    </main>
  );
}

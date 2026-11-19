export interface SessionResources {
  start(): Promise<number>;
  stop(id: number): Promise<void>;
  keepScreenOn(enabled: boolean): Promise<boolean>;
}

export class LifecycleState {
  active: boolean = false;
  foreground: boolean = true;
  keepScreenOn: boolean = false;
  taskId: number = -1;
  taskState: string = 'idle';
  detail: string = '';
}

// A single serialized resource owner: a late grant must be released after Stop.
export class SessionLifecycle {
  state: LifecycleState = new LifecycleState();
  private resources: SessionResources;
  private event: (message: string) => void;
  private queue: Promise<void> = Promise.resolve();
  private owned: boolean = false;
  private blocked: boolean = false;
  private cancelledGrant: number = -1;
  private cancelDetail: string = "";

  constructor(resources: SessionResources, event: (message: string) => void) {
    this.resources = resources;
    this.event = event;
  }

  setActive(active: boolean): void {
    if (this.state.active === active) return;
    this.state.active = active;
    if (active) this.blocked = false;
    this.event(active ? '投屏会话开始' : '投屏会话结束');
    this.schedule();
  }

  setForeground(foreground: boolean): void {
    this.state.foreground = foreground;
    if (foreground && !this.owned) this.blocked = false;
    this.event(foreground ? '应用进入前台' : '应用进入后台');
    this.schedule();
  }

  retry(): void {
    if (!this.state.foreground || !this.state.active || this.owned) return;
    this.blocked = false;
    this.schedule();
  }

  cancelled(id: number, reason: string): void {
    if (this.state.taskState === "requesting") {
      this.cancelledGrant = id;
      this.cancelDetail = reason;
      return;
    }
    if (id !== this.state.taskId) return;
    this.owned = false;
    this.state.taskId = -1;
    this.state.taskState = 'cancelled';
    this.state.detail = reason;
    this.blocked = true;
    this.event(reason);
  }

  suspended(id: number, suspended: boolean, reason: string): void {
    if (!this.owned || id !== this.state.taskId) return;
    this.state.taskState = suspended ? 'suspended' : 'active';
    this.state.detail = suspended ? reason : '';
    this.event(suspended ? reason : '系统恢复后台任务');
  }

  settled(): Promise<void> { return this.queue; }

  private schedule(): void {
    this.queue = this.queue.then(async () => {
      this.state.keepScreenOn = await this.resources.keepScreenOn(this.state.active && this.state.foreground);
      if (this.state.active && this.state.foreground && !this.owned && !this.blocked) {
        this.state.taskState = 'requesting';
        this.cancelledGrant = -1;
        try {
          const id = await this.resources.start();
          if (id >= 0 && id === this.cancelledGrant) {
            await this.resources.stop(id);
            this.blocked = true;
            this.state.taskState = 'cancelled';
            this.state.detail = this.cancelDetail;
            this.event(this.cancelDetail);
          } else {
            this.state.taskId = id;
            this.owned = true;
            this.state.taskState = 'active';
            this.state.detail = '';
            this.event('后台任务已申请 id=' + id);
          }
        } catch (e) {
          this.blocked = true;
          this.state.taskState = 'failed';
          this.state.detail = (e as Error).message;
          this.event('后台任务申请失败：' + this.state.detail);
        }
      }
      if (!this.state.active) {
        await this.resources.stop(this.state.taskId);
        this.owned = false;
        this.state.taskId = -1;
        this.state.taskState = 'idle';
        this.state.detail = '';
      }
      // Desired state may have changed while platform calls were pending.
      this.state.keepScreenOn = await this.resources.keepScreenOn(this.state.active && this.state.foreground);
    }).catch((e: Error) => {
      this.state.detail = e.message;
      this.event('会话资源操作失败：' + e.message);
    });
  }
}
